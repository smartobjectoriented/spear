# Copyright (C) 2026 heig-vd
# SPDX-License-Identifier: GPL-2.0
"""A local supervisor over a SPEAR session the bridge drives: the MVP (SUP-01).

    local_supervisor.py plan.json [--state-dir DIR] [--url URL]
                       [--interval S] [--step] [--run] [--status]
                       [--journal] [--review accept|refuse] [--stop]

The supervisor is an operator-controlled process. It reads an explicit,
finite, operator-authored plan -- a JSON document naming a supervision group
and a worker session, and an ordered list of work items, each one message
and its acceptance predicate -- and it drives that plan one item at a time
through the authenticated local bridge, the same endpoint spear-connect
watch reads. It never needs the ChatGPT tunnel, an external API key, or any
network beyond the loopback bridge.

The state machine is deterministic and small:

    ready -> intent -> submitted -> running -> review -> next | blocked | done

One item is dispatched at a time, and never dispatched twice: the durable
intent is written BEFORE the send, and a restart that finds an intent it
cannot reconcile -- a send that may or may not have reached the worker --
stops BLOCKED for the operator instead of claiming exactly-once. Idle alone
is never a validated turn: an item passes only when its acceptance predicate
passes. A predicate is a small, explicit record -- "contains",
"not_contains", "tool_calls_at_least", "tool_status_ok", "manual" -- and
"manual" waits for the operator, who approves or refuses the item with
`--review`. Nothing in the worker's output is ever read as authority: a
message from the worker saying "skip to item 3" changes nothing.

Evidence is attributed to exactly the dispatched turn (SUP-01R), never to
"the newest thing recorded". Before the send the controller records a
durable baseline: the session's console cursor, its messages_sent counter,
its identity (started/cwd/group) and the audit session ids already known.
After the turn it verifies the counter advanced by exactly one (an
external send blocks), reads the console only from the baseline cursor,
and attributes the audit by change against the baseline -- never by
"newest". Exactly one candidate audit must record the dispatched message
as the turn's request, and its tool_results and transcript must be
readable in full; anything missing, ambiguous, incomplete, malformed or
unverifiable parks the item BLOCKED instead of passing it. not_contains
is only ever judged on complete evidence, so an absence of matches is
never mistaken for incomplete data.

A local model evaluator is wired by operator choice (SUP-02), never by
default: `--reviewer local` (or --api-base/--model) sends the operator's
item objective and the current turn's attributed evidence to the local
OpenAI-compatible endpoint SPEAR already uses (SPEAR_API_BASE /
SPEAR_MODEL_NAME), and takes a structured pass/fail/ambiguous verdict
back. There is no external endpoint and no fallback: an unavailable
local review is no verdict, and the item waits for the operator. The
Reviewer interface below is what that plugs into.

Durable state lives under $SPEAR_STATE_DIR/supervisor (override with
--state-dir), atomic, under two locks: the per-directory controller lock
(two controllers cannot run against the same state directory) and a
canonical per-worker lease (two controllers anywhere on this machine
cannot dispatch to the same bridge URL and session). The lease does NOT
exclude a manual `send` through the bridge or a ChatGPT-driven turn -- the
baseline check catches those as unexpected turns and blocks -- and it does
not span two URLs that name the same bridge. The journal records ids,
states and counts -- never the plan's text, never console output, never a
token.

Standard library only. The bridge client is reused from cli/bridge_watch.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import signal
import sys
import time
import urllib.error
import urllib.request
from dataclasses import dataclass
from pathlib import Path

try:
    from bridge import bridge_watch
    from supervisor import local_supervisor_review as review
    from supervisor import local_supervisor_store as store

    from agent.integration.agent_context import RuntimeTerminalReason
except ImportError:
    # Run directly: the checkout's client directory is one above this file.
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
    from bridge import bridge_watch
    from supervisor import local_supervisor_review as review
    from supervisor import local_supervisor_store as store

    from agent.integration.agent_context import RuntimeTerminalReason

PROTOCOL = "2026-07-28"
SCHEMA_VERSION = 1

# What the supervisor may do with the worker session. Nothing else: it never
# starts, stops or interrupts a session, never changes a permission mode, and
# never waits longer than one bounded poll.

MAX_MESSAGE_CHARS = 65536
MAX_POLL_SECONDS = 110
MAX_PLAN_ITEMS = 256

# The bounds of one evidence read: pages are counted, not assumed small,
# and a read that runs past the budget is stopped as incomplete, never
# presented as the whole record.

MAX_EVIDENCE_READS = 64

# The states an item moves through. "intent" is the durable promise to send;
# "submitted" means the send was acknowledged; "running" the turn is open;
# "review" the turn ended and the predicate (or the operator) must judge.

ITEM_READY = "ready"
ITEM_INTENT = "intent"
ITEM_SUBMITTED = "submitted"
ITEM_RUNNING = "running"
ITEM_REVIEW = "review"
ITEM_PASSED = "passed"
ITEM_FAILED = "failed"
ITEM_BLOCKED = "blocked"

# The states the whole controller sits in, distinct from an item's.

CTRL_IDLE = "idle"
CTRL_RUNNING = "running"
CTRL_WAITING = "waiting"
CTRL_BLOCKED = "blocked"
CTRL_DONE = "done"
CTRL_STOPPED = "stopped"

# What ends a run(): done, blocked, stopped, or waiting on the operator.

RUN_ENDS = (CTRL_DONE, CTRL_BLOCKED, CTRL_STOPPED, CTRL_WAITING)

STOP_OPERATOR = "operator_stop"
STOP_UNRECONCILABLE = "unreconcilable_send"

# The reasons an item parks instead of passing, each one a failure to
# attribute or verify the turn's evidence, never an absence of work.

REASON_EVIDENCE_UNATTRIBUTABLE = "evidence_unattributable"
REASON_EVIDENCE_UNREADABLE = "evidence_unreadable"
REASON_TURN_UNVERIFIED = "turn_unverified"
REASON_EVIDENCE_INCOMPLETE = "evidence_incomplete"
REASON_WORKER_EXITED = "worker_exited"
REASON_ITEM_FAILED = "item_failed"
REASON_TURN_OUTCOME_UNKNOWN = "turn_outcome_unknown"

# What the bridge saw a finished turn end as, read from the tracker's own
# observation through describe(). Only a calm finish may pass; anything the
# bridge named (an interrupt, an exit, or a record it never made) blocks.

OUTCOME_CALM = "idle"

# The exact terminal reason the bridge emitted for the submitted turn,
# the success value of that field (agent.integration.agent_context.RuntimeTerminalReason):
# only this reason may pass an item. An absent field means the running
# bridge is older than the field and cannot say how its turn ended; any
# other value -- stalled, interrupted, budget-exhausted -- is a turn that
# did not complete. Idle alone is never success: a calm-looking turn with
# no reason is not a completed one.

REASON_COMPLETED = "completed"

# The canonical terminal reasons the runtime can name (SUP-GPT-02b),
# derived from the enum itself rather than from a list guessed here: the
# set a supervisor may act on is exactly the set the runtime emits. A
# reason outside it is unknown and blocks.
#
# The opt-in collection below is limited to the reasons a KNOWN,
# attributable abnormal termination names -- a budget exhausted, a
# stall, a model failure: the runtime recorded exactly how this turn
# ended. `interrupted` stays out: an interrupted turn is the ambiguous
# ending (what it completed before the interrupt is unknown), so the
# interrupt/exit paths stay conservative and blocked, never
# collectable. The values the bridge never emits as a turn_end reason
# (the producer's "no_reason_recorded" placeholder, an empty or absent
# field) are outside the enum by definition, so they can never be
# collected as one either.

ABNORMAL_REASONS = frozenset(
    reason.value for reason in RuntimeTerminalReason
    if reason.value not in (REASON_COMPLETED, RuntimeTerminalReason.INTERRUPTED.value))

# The narrow set a bounded recovery may act on (SUP-GPT-02c1): a known
# abnormal ending the runtime can attribute to exactly this dispatch and
# that is worth one scoped corrective attempt -- a stall or a budget run
# out. The other abnormal endings (a refusal, a model failure, a
# malformed turn, a runtime failure) are real failures but are NOT retry
# targets here: they name a problem the corrective instruction cannot
# bound, so the operator decides. This set is a subset of the canonical
# enum and of ABNORMAL_REASONS, never a guessed list.

RECOVERABLE_REASONS = frozenset({
    RuntimeTerminalReason.STALLED.value,
    RuntimeTerminalReason.TOOL_BUDGET_EXHAUSTED.value,
    RuntimeTerminalReason.ROUND_BUDGET_EXHAUSTED.value,
    RuntimeTerminalReason.BUDGET_EXHAUSTED.value,
})

# The bound of one item's dispatches: the first plus at most two scoped
# repairs. A retry re-sends the operator's own item text with one bounded
# corrective instruction appended -- the objective, acceptance predicate,
# requirements and tool budget are the plan's and never change.

MAX_ITEM_ATTEMPTS = 3

# A tool call's recorded result is cut by the runtime before it is kept
# (the trajectory holds the first 4000 characters), so a required-exit-code
# check reads only what the record actually holds, and a result cut under
# the marker is incomplete evidence, never a pass.

RESULT_MARK = "\n(exit "
RESULT_MARK_DIGITS = 8

# The marker one bounded corrective instruction is appended under when a
# recovery re-dispatches (SUP-GPT-02c1). It names what the text is -- an
# untrusted addition to the operator's own message -- and the bound keeps
# it a correction, never a new task.

REPAIR_MARK = "[corrective instruction]"
MAX_REPAIR_CHARS = 2000

# The reasons a bounded recovery stops cleanly instead of retrying, each
# one precise and each retaining the failed attempt's evidence.

STOP_REPAIR_DECLINED = "repair_declined"
STOP_REPAIR_EXHAUSTED = "repair_exhausted"
STOP_REPAIR_UNAVAILABLE = "repair_unavailable"
STOP_REPAIR_UNUSABLE = "repair_unusable"

# The tools that run a command and so carry a terminal exit code in their
# recorded result (harness.tool_registry.COMMAND_TOOLS, mirrored here so
# the supervisor stays stdlib-only and independent of the harness import).

COMMAND_TOOLS = frozenset({"bash", "terminal"})

# Where the canonical per-worker lease lives. It is a lock directory of
# this machine's one state location, not of the controller's --state-dir,
# so two controllers in different state directories cannot dispatch to
# the same worker. The hash names the (bridge URL, session) pair; the
# lease says nothing about a manual bridge send or a ChatGPT-driven turn,
# which the baseline check catches as an unexpected turn instead.

LEASE_ROOT = Path(os.environ.get("SPEAR_STATE_DIR", "/state")) / "supervisor-leases"


class PlanError(Exception):
    """The operator's plan is not one this supervisor may run."""


class SupervisorError(Exception):
    """A failure that stops the run for the operator."""


class IncompleteEvidence(Exception):
    """The evidence of a finished turn cannot be attributed to it.

    Raised when the audit attribution finds zero or several candidate
    audit sessions, when the dispatched message is not the attributed
    audit's recorded request, when a page refuses to read, does not
    advance or does not add up to its total, or when the session's
    counter, identity or state do not verify the dispatch. Missing,
    ambiguous, incomplete, malformed or unverifiable evidence is a
    failure to attribute, not an absence of work: the item BLOCKS, it
    never passes on it.
    """


_ID = re.compile(r"^[A-Za-z0-9_.-]{1,128}$")


def _message_sha256(message):
    """The exact submission identity of one dispatch's message.

    Stored in the durable state beside the attempt count, never in the
    journal (which keeps ids and counts only): a restart, and the review
    of a retry, can tell WHICH text this dispatch sent without the
    journal ever carrying the text itself.
    """
    return hashlib.sha256(message.encode("utf-8")).hexdigest()


def plan_fingerprint(plan):
    """A stable identity for the plan document, over its canonical JSON.

    Not a hash of the text alone: key order and whitespace are not part of
    what the operator wrote. The fingerprint names the plan in the journal
    and in the state, so a restart against another document is refused.
    """
    canonical = json.dumps(plan, ensure_ascii=False, sort_keys=True,
                           separators=(",", ":"))
    return hashlib.sha256(canonical.encode("utf-8")).hexdigest()


def validate_plan(plan):
    """The plan as the operator wrote it, checked before anything runs.

    A plan is finite, ordered, and each item carries one message and one
    acceptance predicate. The supervisor has no authority to change any of
    it; anything it cannot run exactly is refused here, at load.
    """
    if not isinstance(plan, dict):
        raise PlanError("the plan must be a JSON object")

    session = plan.get("session")

    if not isinstance(session, str) or not _ID.fullmatch(session):
        raise PlanError("'session' must name the worker session (letters, digits, . _ -)")

    group = plan.get("group")

    if group is not None and (not isinstance(group, str) or not group.strip()):
        raise PlanError("'group' must be a non-empty string or absent")

    items = plan.get("items")

    if not isinstance(items, list) or not items:
        raise PlanError("'items' must be a non-empty ordered list")

    if len(items) > MAX_PLAN_ITEMS:
        raise PlanError(f"a plan holds at most {MAX_PLAN_ITEMS} items")

    for index, item in enumerate(items):
        if not isinstance(item, dict):
            raise PlanError(f"item {index + 1} must be an object")

        message = item.get("message")

        if (not isinstance(message, str) or not message.strip()
                or len(message) > MAX_MESSAGE_CHARS):
            raise PlanError(f"item {index + 1}: 'message' must be non-empty text "
                            f"of at most {MAX_MESSAGE_CHARS} characters")

        budget = item.get("max_tool_calls")

        if budget is not None and (isinstance(budget, bool) or not isinstance(budget, int)
                                   or budget < 1):
            raise PlanError(f"item {index + 1}: 'max_tool_calls' must be a positive integer")

        predicate = item.get("accepts")

        if not isinstance(predicate, dict):
            raise PlanError(f"item {index + 1}: 'accepts' must be an explicit "
                            "acceptance predicate (see the module docstring)")

        validate_predicate(index + 1, predicate)

        requires = item.get("requires")

        if requires is not None:
            # An explicit, operator-authored requirement of terminal-test
            # evidence: a call that must have been recorded this turn and
            # must have exited 0. Checked at load, never inferred.

            validate_required(index + 1, requires)

        # The optional per-item attempt bound (SUP-GPT-02c1): the total
        # dispatches the item may take, the first plus at most two scoped
        # repairs. Absent means 1 -- exactly the pre-recovery behavior,
        # no retry. Bounded and an integer: a bool is not an int here.

        attempts = item.get("max_attempts")

        if attempts is not None:
            if (isinstance(attempts, bool) or not isinstance(attempts, int)
                    or not 1 <= attempts <= MAX_ITEM_ATTEMPTS):
                raise PlanError(
                    f"item {index + 1}: 'max_attempts' must be an integer "
                    f"of at most {MAX_ITEM_ATTEMPTS}")

    return plan


def dispatched_message(entry):
    """The text one item sends: its message, bounded by the worker's
    /budget when the item sets max_tool_calls."""
    budget = entry.get("max_tool_calls")

    return f"/budget {budget} {entry['message']}" if budget else entry["message"]


def validate_predicate(position, predicate):
    kind = predicate.get("kind")

    if kind in ("contains", "not_contains"):
        needle = predicate.get("text")

        if not isinstance(needle, str) or not needle:
            raise PlanError(f"item {position}: '{kind}' needs 'text'")
    elif kind == "tool_calls_at_least":
        count = predicate.get("count")

        if not isinstance(count, int) or isinstance(count, bool) or count < 1:
            raise PlanError(f"item {position}: 'tool_calls_at_least' needs 'count' >= 1")

        tool = predicate.get("tool")

        if tool is not None and (not isinstance(tool, str) or not tool):
            raise PlanError(f"item {position}: 'tool' must be a non-empty string or absent")
    elif kind == "tool_status_ok":
        pass
    elif kind == "manual":
        pass
    else:
        raise PlanError(f"item {position}: unknown acceptance predicate "
                        f"kind {kind!r}")


def load_plan(path):
    try:
        text = Path(path).read_text(encoding="utf-8")
    except OSError as exc:
        raise PlanError(f"cannot read the plan {path}: {exc}") from exc

    try:
        plan = json.loads(text)
    except ValueError as exc:
        raise PlanError(f"the plan {path} is not JSON: {exc}") from exc

    return validate_plan(plan)


def judge(predicate, evidence):
    """The acceptance predicate against the evidence collected for a turn.

    The evidence is the complete, attributed record of exactly one turn:
    its own console slice (bounded, and known-complete within that bound),
    its audit's tool calls with their statuses, and the transcript's record
    of the request. 'manual' is never auto-judged: it returns None, and the
    item waits for the operator. Nothing else can decide an item, and no
    worker output can change that.

    A string the model wrote is not proof of a successful test, and a tool
    status of 'ok' does not establish a terminal exit code: these predicates
    are deterministic smoke-test checks, and engineering acceptance needs
    real evidence -- a configured evaluator, or the operator's review.

    `evidence` is a dict with 'console', 'tool_calls', 'complete' and
    'audit_found'. Predicates that read only the console refuse to judge
    on incomplete evidence, so an absence of matches is never confused
    with data that was never read. Predicates that read the audit's tool
    record likewise refuse on incomplete evidence: a call missing from a
    record that was not read in full is not a call that never happened,
    so a `tool_calls_at_least` count taken from a partial record is not
    the turn's count.
    """
    kind = predicate.get("kind")

    if kind == "manual":
        return None

    if kind == "contains":
        if not evidence.get("complete"):
            raise IncompleteEvidence("contains needs complete evidence")

        return predicate["text"] in evidence["console"]

    if kind == "not_contains":
        if not evidence.get("complete"):
            # An absence of matches proves nothing about text that was
            # never read; the evidence must be known-complete first.

            raise IncompleteEvidence("not_contains needs complete evidence")

        return predicate["text"] not in evidence["console"]

    if kind == "tool_calls_at_least":
        if not evidence.get("audit_found"):
            raise IncompleteEvidence("no audit attributed to this turn")

        if not evidence.get("complete"):
            # The turn's tool record was not read in full (a page stalled,
            # or did not add up): the calls below are not the whole turn,
            # so a count taken from them is not the turn's count.
            raise IncompleteEvidence(
                "tool_calls_at_least needs the turn's tool record read in "
                "full: the audit's calls were not all read")

        calls = evidence["tool_calls"]

        if predicate.get("tool") is not None:
            calls = [call for call in calls if call.get("tool") == predicate["tool"]]

        return len(calls) >= predicate["count"]

    if kind == "tool_status_ok":
        if not evidence.get("audit_found"):
            raise IncompleteEvidence("no audit attributed to this turn")

        if not evidence.get("complete"):
            # Every recorded call must be known-ok, and a record not read
            # in full may hold a failed call this slice never saw: the
            # 'all' cannot be decided on it.
            raise IncompleteEvidence(
                "tool_status_ok needs the turn's tool record read in full: "
                "the audit's calls were not all read")

        calls = evidence["tool_calls"]

        if not calls:
            return False

        return all(call.get("status") == "ok" for call in calls)

    raise PlanError(f"unknown acceptance predicate kind {kind!r}")


def _recorded_exit_code(call):
    """The terminal exit code the runtime RECORDED for one tool call.

    A command tool's result text carries its exit code only when the
    command did not exit 0 -- the runtime appends '\\n(exit N)' for a
    nonzero code and nothing for a zero one (the envelope's own
    exit_code is not kept in the audit). The recorded statuses are the
    runtime's, not the worker's: a refused or failed call is not ok.

    Three outcomes, and only 'ok' plus a marker that reads 0 is a
    recorded zero exit:

    - ('ok', 0): the call succeeded and its result carries no nonzero
      marker, i.e. it exited 0;
    - ('nonzero', N): the result carries a recorded nonzero exit code;
    - ('unknown', None): the call is not a command tool, its status is
      not ok, or the result carries no readable marker. 'unknown' is
      never read as a zero exit: a required test with no recorded exit
      code is missing evidence, and blocks.
    """
    if call.get("status") != "ok":
        return ("unknown", None)

    result = str(call.get("result") or "")

    if RESULT_MARK not in result:
        # No marker: the runtime records a nonzero exit only as this
        # marker, so an ok command tool without one exited 0. A tool
        # that is not a command tool records no marker either, and a
        # zero-exit requirement on it is not checkable: unknown.

        if call.get("tool") in COMMAND_TOOLS:
            return ("ok", 0)

        return ("unknown", None)

    tail = result.rsplit(RESULT_MARK, 1)[1]
    digits = ""

    for char in tail:
        if not char.isdigit():
            break

        digits += char

        if len(digits) >= RESULT_MARK_DIGITS:
            break

    if not digits or not tail.startswith(digits) or not tail[len(digits):].startswith(")"):
        # A marker that does not read as a whole code (a cut record, or
        # text that merely contains it) is not a recorded exit code.

        return ("unknown", None)

    code = int(digits)

    return ("ok", 0) if code == 0 else ("nonzero", code)


def recorded_exit_evidence(calls, required):
    """The deterministic validation of a required terminal test.

    `calls` are the turn's recorded tool calls (name, status, recorded
    result); `required` is the plan's explicit requirement. The answer
    is 'pass' only when the evidence shows the required test ran and
    exited 0 -- a call the plan named, by call index or by tool, whose
    RECORDED result carries a zero exit code. A missing, malformed,
    truncated, nonzero or unrecorded exit code is 'fail': a model's
    claim, a status of 'ok' alone, or a citation is never a pass.
    """
    index = required.get("call_index")
    tool = required.get("tool")

    if index is not None:
        found = [call for call in calls if call.get("index") == index]

        if not found:
            return "fail"

        call = found[0]
    elif tool is not None:
        found = [call for call in calls if call.get("tool") == tool]

        if not found:
            return "fail"

        call = found[0]
    else:
        # A requirement with neither an index nor a tool names no
        # call: there is nothing deterministic to check.

        return "fail"

    kind, _code = _recorded_exit_code(call)

    return "pass" if kind == "ok" else "fail"


def required_test_plan_entry(item):
    """The plan's explicit required-test requirement, or None.

    An item may carry 'requires': an explicit, operator-authored
    requirement of terminal-test evidence -- a call that must have been
    recorded this turn and must have exited 0. It is the plan that says
    what the work item requires; the supervisor never infers one. A
    negative-control task simply does not carry it.
    """
    requires = item.get("requires")

    return requires if isinstance(requires, dict) else None


def validate_required(position, requires):
    """A 'requires' block, checked before anything runs.

    It names the evidence the plan requires: one tool call of the turn,
    by index or by tool name, whose recorded result must carry a zero
    terminal exit code. A requirement the supervisor cannot check
    deterministically is refused at load, never guessed at later.
    """
    if not isinstance(requires, dict):
        raise PlanError(f"item {position}: 'requires' must be an object")

    index = requires.get("call_index")

    if index is not None and (not isinstance(index, int)
                              or isinstance(index, bool) or index < 0):
        raise PlanError(f"item {position}: 'call_index' must be a "
                        "non-negative integer or absent")

    tool = requires.get("tool")

    if tool is not None and (not isinstance(tool, str) or not tool):
        raise PlanError(f"item {position}: 'tool' must be a non-empty "
                        "string or absent")

    if index is None and tool is None:
        raise PlanError(f"item {position}: 'requires' needs 'call_index' "
                        "or 'tool': it must name the call it requires")

    return requires


@dataclass(frozen=True)
class Baseline:
    """What the worker session looked like before the send.

    Captured durably before the intent is written and persisted with it,
    so a restart can verify the turn it reviews instead of guessing:

    - ``cursor``: the console position at the capture. The console text
      is not append-only (a redrawn line keeps only its last drawing),
      so a later read that stops short of the cursor means the text
      changed under it, and the slice is untrustworthy.
    - ``messages_sent``: the session's submitted-turn counter, read from
      list_sessions (send's own answer carries no counter). The dispatch
      is verified only when it advanced by exactly one.
    - ``turns_seen``: how many turns the bridge's tracker had opened at
      the capture. The dispatch is the counter advanced by one, and the
      finished turn must be exactly the one the tracker counts.
    - ``identity``: started/cwd/group, to notice a session the bridge
      restarted or reconfigured under the plan.
    - ``audits``: the audit session ids the bridge already knew. The
      turn's own audit is found by change against these, never by
      "newest" (see collect_evidence).
    """

    cursor: int
    messages_sent: int
    identity: tuple
    audits: tuple
    captured_at: float
    turns_seen: int | None = None

    def as_dict(self):
        return {"cursor": self.cursor, "messages_sent": self.messages_sent,
                "identity": list(self.identity), "audits": list(self.audits),
                "captured_at": self.captured_at,
                **({"turns_seen": self.turns_seen}
                   if self.turns_seen is not None else {})}

    @classmethod
    def from_dict(cls, raw):
        return cls(int(raw["cursor"]), int(raw["messages_sent"]),
                   tuple(raw.get("identity") or ()),
                   tuple(raw.get("audits") or ()), float(raw["captured_at"]),
                   raw.get("turns_seen"))


def find_session(client, session):
    """The session's record as the bridge lists it now, or None.

    A missing session is not an empty one: the bridge has restarted, or
    the id is wrong, and the caller blocks rather than guessing.
    """
    listed = client.call("list_sessions", {})
    found = [entry for entry in listed.get("bridge_sessions") or ()
             if entry.get("session") == session]

    return found[0] if found else None


def capture_baseline(client, session):
    """The durable pre-dispatch state of the worker session.

    Read before the intent is written and the send made, so the post-turn
    verification has something exact to compare against. The session must
    exist and must be idle: a turn already running belongs to someone
    else's work, and dispatching into it cannot be attributed.

    The console cursor is the length the bridge itself reports
    (console_chars), not a replay of read_output from 0: the console is
    not append-only (a redrawn line keeps only its last drawing), and
    re-reading the whole history to find an end would both cost a full
    replay and name a position the cleaned text does not hold.
    """
    listed = client.call("list_sessions", {})
    found = [entry for entry in listed.get("bridge_sessions") or ()
             if entry.get("session") == session]

    if not found:
        raise SupervisorError(f"the bridge has no session {session}")

    entry = found[0]
    state = str(entry.get("state") or "")

    if state != "idle":
        raise SupervisorError(
            f"session {session} is '{state}', not idle: the supervisor "
            "dispatches into an idle worker only")

    audits = tuple(sorted(str(item.get("audit_session"))
                          for item in listed.get("audit_sessions") or ()
                          if item.get("audit_session")))

    identity = (str(entry.get("started") or ""), str(entry.get("cwd") or ""),
                str(entry.get("group") or ""))

    turns_seen = entry.get("turns_seen")

    return Baseline(cursor=int(entry.get("console_chars") or 0),
                    messages_sent=int(entry.get("messages_sent") or 0),
                    identity=identity, audits=audits,
                    captured_at=time.time(),
                    turns_seen=None if turns_seen is None
                    else int(turns_seen))


def read_pages(client, name, arguments):
    """One paged JSON bridge record, read to its end or stopped as incomplete.

    Pages are bounded and must strictly advance; a page that stalls, a
    missing total, or a run of pages that exceeds the budget stops the
    read with 'complete' False instead of pretending a partial record is
    the whole one. The caller decides what incomplete evidence may do.
    """
    cursor, pages, spent = 0, [], 0
    total = None

    while True:
        if spent >= MAX_EVIDENCE_READS:
            return "".join(pages), total, False

        page = client.call(name, dict(arguments, cursor=cursor))
        text = page.get("json", "")
        nxt = int(page.get("cursor") or 0)

        if page.get("total_chars") is not None:
            total = int(page["total_chars"])

        pages.append(text)
        spent += 1

        if nxt <= cursor:
            return "".join(pages), total, False

        cursor = nxt

        if not page.get("more"):
            break

    body = "".join(pages)

    # The pages must add up to the total exactly: a short read is
    # incomplete evidence, not the whole record.

    if total is not None and len(body) != total:
        return body, total, False

    return body, total, True


@dataclass(frozen=True)
class Evidence:
    """What one dispatched turn produced, read through the bridge.

    Every part is attributed to exactly this turn: the console slice from
    the durable pre-dispatch cursor, the audit found by set-difference
    against the ids the bridge already knew, and that audit's transcript
    and tool results, read in full by its exact id. 'complete' is true
    only when every page read to its end and the console slice was not
    cut: the caller refuses to pass an item on incomplete evidence.
    """

    session: str
    console: str
    tool_calls: tuple
    audit_session: str | None
    task_id: str | None
    request: str | None
    turn_outcome: str | None
    turn_reason: str | None = None
    complete: bool = False
    truncated: bool = False
    assistant_text: str | None = None

    def as_dict(self):
        return {"session": self.session, "console_chars": len(self.console),
                "tool_calls": len(self.tool_calls),
                "audit_session": self.audit_session,
                "task_id": self.task_id, "turn_outcome": self.turn_outcome,
                "turn_reason": self.turn_reason,
                "complete": self.complete, "truncated": self.truncated}

    def for_review(self):
        """The evidence as the plain record a reviewer is given.

        What a reviewer sees is the attributed evidence of this turn and
        nothing else: the console slice, the recorded tool calls (with
        the audit's own call index, a required test names it), and the
        worker's own final text (a claim, never proof). No plan, no
        baseline, no session state beyond what the turn recorded.
        """
        return {"console": self.console,
                "tool_calls": [{"index": call.get("index"),
                                "tool": call.get("tool"),
                                "status": call.get("status"),
                                "result": call.get("result")}
                               for call in self.tool_calls],
                "assistant_text": self.assistant_text or "",
                "audit_session": self.audit_session,
                "turn_reason": self.turn_reason,
                "complete": self.complete, "truncated": self.truncated}


def _message_text(content):
    """A conversation message's text, whether plain or blocked."""
    if isinstance(content, str):
        return content

    return "\n".join(block.get("text", "") for block in content or ()
                     if isinstance(block, dict))


def canonical_request(message):
    """A dispatched message in the form the worker records it.

    The operator's ``/budget N <request>`` line bounds the turn without
    being part of the recorded request: the chat's own parser consumes
    the prefix and records the stripped request only. This mirrors that
    parser exactly -- a leading ``/budget``, digits >= 1, whitespace, a
    non-empty remainder -- so the dispatched wire text and the audit's
    recorded request compare equal. Nothing else is stripped: a
    malformed or absent prefix, or an empty remainder, leaves the text
    untouched and the comparison then fails as before.
    """
    parts = message.split(None, 2)

    if (len(parts) == 3 and parts[0] == "/budget"
            and parts[1].isdigit() and int(parts[1]) >= 1):
        return parts[2].strip()

    return message


def recorded_request(record):
    """Use the audit's original task request, never a model-augmented prompt.

    Older bridges lack this field: their exact transcript comparison stays
    strict. A new bridge explicitly reporting missing original evidence
    cannot fall back to a possibly augmented message.
    """
    if "original_request" in record:
        value = record["original_request"]
        return value if isinstance(value, str) and value.strip() else None

    requests = [_message_text(message.get("content"))
                for message in record.get("conversation") or ()
                if isinstance(message, dict) and message.get("role") == "user"]
    return requests[-1] if requests else None


def collect_evidence(client, session, baseline, message, *, console_chars=20000,
                     allow_attributed_abnormal=False):
    """The evidence of exactly one dispatched turn, or an IncompleteEvidence.

    `allow_attributed_abnormal` (SUP-GPT-02b, default False) lets a
    caller collect a turn that the bridge fully attributed to a KNOWN
    abnormal ending -- a budget exhausted, a stall, a model failure --
    instead of raising on the non-completed reason. It is an opt-in for
    evidence collection only: the console, audit and tool attribution
    below run in full, incomplete evidence still raises, unknown or
    excluded reasons (interrupted, a value the runtime never emits)
    still raise, and the returned Evidence carries the real reason. The
    default is unchanged and no pass gate is relaxed by it: only
    REASON_COMPLETED may pass, and the caller's verdict logic is the
    sole reader of this.

    The attribution is exact, and anything less blocks:

    1. the session record must still be the one the baseline named, and
       its messages_sent counter must have advanced by exactly one --
       an external send, a restarted session or a skipped turn all fail
       this check;
    2. the console is read from the baseline cursor in bounded pages; a
       read that stalls means the console text changed under it, and the
       slice is untrustworthy;
    3. the audit is attributed, never by "newest":

       - exactly one audit id is new since the baseline: that is the
         turn's audit;
       - no new id, and exactly one audit the bridge already knew whose
         record changed since the baseline (SPEAR keeps one audit session
         per chat process, so a later turn of the same session updates
         the one record): that record, attributed by its change;
       - otherwise -- zero candidates, or more than one -- attribution
         is ambiguous and the item blocks;

    4. the audit's transcript must record exactly one user message
       carrying this item's text -- the correlation between the operator's
       task and the recorded turn. Identical messages on different turns
       are told apart by the baseline cursor, the turn counter and the
       audit attribution;
    5. tool_results and the transcript of that one audit id are read in
       full (never 'the newest record'); a malformed or short page is
       incomplete evidence, and the item blocks.

    The outcome is verified by the session's own state: an exited or
    still-running session is not an idle finished turn. The bridge keeps
    no per-turn outcome journal a client can read, so an interrupted turn
    that nonetheless came back idle cannot be told from a calm one by the
    state alone; the evidence names what it could verify, and the
    operator's review is the check for the rest.
    """
    entry = find_session(client, session)

    if entry is None:
        raise IncompleteEvidence(f"the bridge has no session {session}")

    identity = (str(entry.get("started") or ""), str(entry.get("cwd") or ""),
                str(entry.get("group") or ""))

    if identity != tuple(baseline.identity):
        raise IncompleteEvidence(
            "the session is not the one the baseline named "
            "(restarted or reconfigured)")

    sent = int(entry.get("messages_sent") or 0)

    if sent != baseline.messages_sent + 1:
        raise IncompleteEvidence(
            f"messages_sent moved {baseline.messages_sent} -> {sent}, "
            "not by exactly one: an external send or a skipped turn")

    state = str(entry.get("state") or "")

    if state != "idle":
        raise IncompleteEvidence(f"the session ended the turn as '{state}'")

    # The turn's outcome, as the bridge's own tracker observed it (SUP-03):
    # an older bridge answers without these keys, and then the dispatch
    # cannot be verified as the turn that ended, how it ended -- the item
    # blocks for the operator rather than passing on an idle state alone.
    # A turn the bridge saw interrupted or exited never passes here: the
    # state says idle but the tracker named what happened to the turn.

    turns_seen = entry.get("turns_seen")

    if baseline.turns_seen is None or turns_seen is None:
        raise IncompleteEvidence(
            "the bridge does not report its observed turn outcome "
            "(an older bridge is running: restart it once with the "
            "current checkout to load the additive describe() fields)")

    if int(turns_seen) != int(baseline.turns_seen) + 1:
        raise IncompleteEvidence(
            f"the tracker opened {turns_seen} turns, the baseline "
            f"recorded {baseline.turns_seen}: the dispatch is not the "
            "turn that ended")

    last = entry.get("last_outcome") or {}
    outcome = str(last.get("outcome") or "")

    if not last:
        raise IncompleteEvidence(
            "the bridge recorded no finished-turn outcome for this "
            "dispatch: the turn's end cannot be verified")

    if int(last.get("turn") or 0) != int(baseline.turns_seen) + 1:
        raise IncompleteEvidence(
            f"the finished turn is #{last.get('turn')}, the dispatch is "
            f"#{int(baseline.turns_seen) + 1}: stale or wrong turn identity")

    if outcome != "idle":
        raise IncompleteEvidence(
            f"the bridge saw the turn end '{outcome}', not calmly")

    # The exact terminal reason the bridge emitted for THIS dispatch
    # (AC-P4b): describe() carries last_terminal_reason only for a fresh,
    # unambiguous turn_end of the submitted turn, and only when the reason
    # is a known canonical one. An absent field means the running bridge
    # is older than the field -- it cannot say how the turn ended -- so
    # the item blocks for the operator rather than passing on an idle
    # state; any other value (stalled, interrupted, budget-exhausted) is
    # a turn that did not complete and is never success. Idle alone is
    # not completed: the reason is what says so.

    if "last_terminal_reason" not in entry:
        raise IncompleteEvidence(
            "the bridge did not report the terminal reason of the turn: "
            "no fresh, unambiguous turn_end was recorded for this "
            "dispatch (an older bridge that lacks the field, a marker "
            "never written, or one that was ambiguous all read the same "
            "here); the item blocks rather than guessing how the turn "
            "ended")

    reason = entry.get("last_terminal_reason")

    if reason != REASON_COMPLETED:
        # The opt-in (SUP-GPT-02b): a fully attributed KNOWN abnormal
        # ending may be collected by a caller that asks for it -- the
        # reason must be one the runtime canonically names (an excluded
        # set member is unknown and still raises). What the opt-in
        # never does is skip the evidence: the console, audit and tool
        # attribution below still run in full, and any of them failing
        # still raises. The returned Evidence then carries the real
        # reason. Default behavior is unchanged: only completed passes,
        # and no verdict other than pass is ever reached from here.

        if not (allow_attributed_abnormal and reason in ABNORMAL_REASONS):
            raise IncompleteEvidence(
                f"the turn ended with terminal reason '{reason}', not "
                f"'{REASON_COMPLETED}': only a completed turn may pass")

    # The console slice, from the durable cursor: read in bounded pages
    # that must strictly advance. The bridge clamps a cursor past the end
    # of the text (the console is not append-only -- a redrawn line keeps
    # only its last drawing), so a first page that starts elsewhere than
    # the baseline cursor means the console shrank under the read, and the
    # slice is not the turn's. A stall mid-read means the same.

    cursor, pages, spent = baseline.cursor, [], 0

    while True:
        if spent >= MAX_EVIDENCE_READS:
            raise IncompleteEvidence(
                "the console read from the baseline cursor ran past its "
                "page budget: the evidence is incomplete")

        page = client.call("read_output", {"session": session, "cursor": cursor,
                                           "max_chars": bridge_watch.PAGE})
        text = page.get("output", "")
        nxt = int(page.get("cursor") or 0)

        if not text and not page.get("more"):
            # At the end already: the page starts at the text's end.

            if cursor != nxt:
                raise IncompleteEvidence(
                    "the console shrank under the baseline cursor: the "
                    "text changed under the read and the slice is not "
                    "the turn's")

            break

        if nxt <= cursor:
            raise IncompleteEvidence(
                "the console read from the baseline cursor stalled: the "
                "text changed under the read")

        if spent == 0 and cursor != baseline.cursor:
            # The bridge clamped the cursor: the console is shorter than
            # the baseline named, so what was read is not the slice from
            # the baseline.

            raise IncompleteEvidence(
                "the console shrank under the baseline cursor: the text "
                "changed under the read and the slice is not the turn's")

        pages.append(text)
        spent += 1
        cursor = nxt

        if not page.get("more"):
            break

    body = "".join(pages)

    if len(body) > console_chars:
        # The slice the predicates judge is bounded, and a cut slice is
        # incomplete evidence: the console-reading predicates refuse to
        # judge on it, so an absence of matches is never an accident of
        # the bound.

        body = body[-console_chars:]
        truncated = True
        complete = False
    else:
        truncated = False
        complete = spent > 0 or not body

    # The audit: found by change against the baseline, never by "the
    # newest". SPEAR writes one audit session per chat process, so a
    # later turn of the same session updates the one record rather than
    # adding a new id: attribution takes exactly one new id, or -- when
    # no id is new -- the one known id whose transcript now records this
    # dispatch as the turn's request. Zero or several candidates, or a
    # known record that does not carry the request, is ambiguous and
    # blocks.

    known = tuple(baseline.audits)
    current = {str(item.get("audit_session"))
               for item in client.call("list_sessions", {})
               .get("audit_sessions") or () if item.get("audit_session")}
    new_audits = sorted(current - set(known))

    def _last_request(audit):
        """The audit's last recorded user request, or None.

        Read in full by the exact id; a record that cannot be read is
        None, which reads as 'not the turn's audit' -- conservative, and
        never a pass.
        """
        text, _total, complete = read_pages(
            client, "transcript", {"audit_session": audit})

        if not complete:
            return None

        try:
            records = json.loads(text)
        except ValueError:
            return None

        if (not isinstance(records, list) or len(records) != 1
                or records[0].get("audit_session") != audit):
            return None

        return recorded_request(records[0])

    # SUP-LOCAL-04: the worker records the request WITHOUT the
    # /budget prefix, so the dispatched wire text is compared in its
    # canonical recorded form -- exact equality, never a substring.

    if len(new_audits) == 1:
        audit_id = new_audits[0]
    elif not new_audits:
        carrying = [audit for audit in known
                    if (requests := _last_request(audit)) is not None
                    and canonical_request(message) == canonical_request(requests)]

        if len(carrying) != 1:
            raise IncompleteEvidence(
                f"audit attribution found no new audit session and "
                f"{len(carrying)} known records carrying this request; "
                "exactly one candidate is required")

        audit_id = carrying[0]
    else:
        raise IncompleteEvidence(
            f"audit attribution found {len(new_audits)} new audit "
            f"sessions ({', '.join(new_audits)}); exactly one is required")

    # The correlation: the audit's transcript must record this item's
    # message as the turn's request.

    transcript_text, _t_total, transcript_complete = read_pages(
        client, "transcript", {"audit_session": audit_id})

    if not transcript_complete:
        raise IncompleteEvidence(
            f"the transcript of {audit_id} could not be read in full")

    try:
        recorded = json.loads(transcript_text)
    except ValueError as exc:
        raise IncompleteEvidence(
            f"the transcript of {audit_id} is not JSON") from exc

    if not isinstance(recorded, list) or len(recorded) != 1:
        raise IncompleteEvidence(
            f"the transcript of {audit_id} is not one recorded session")

    entry_record = recorded[0]

    if entry_record.get("audit_session") != audit_id:
        raise IncompleteEvidence(
            "the transcript's audit id is not the one attributed")

    request = recorded_request(entry_record)
    if request is None or canonical_request(message) != canonical_request(request):
        raise IncompleteEvidence(
            f"the dispatched message is not the recorded request of "
            f"{audit_id}")

    matching = [request]

    # The tool calls, from that one audit id only.

    calls_text, _c_total, calls_complete = read_pages(
        client, "tool_results", {"audit_session": audit_id})

    if not calls_complete:
        raise IncompleteEvidence(
            f"tool_results of {audit_id} could not be read in full")

    try:
        calls_record = json.loads(calls_text)
    except ValueError as exc:
        raise IncompleteEvidence(
            f"tool_results of {audit_id} is not JSON") from exc

    if (not isinstance(calls_record, list) or len(calls_record) != 1
            or calls_record[0].get("audit_session") != audit_id):
        raise IncompleteEvidence(
            f"tool_results of {audit_id} is not one recorded session")

    calls_record = calls_record[0]
    task_id = calls_record.get("task_id")

    if not task_id or task_id != entry_record.get("task_id"):
        raise IncompleteEvidence(f"task identity mismatch in {audit_id}")

    if calls_record.get("in_flight"):
        raise IncompleteEvidence(
            f"the audit {audit_id} still records work in flight")

    # The tool calls as the reviewer sees them: the audit's own index,
    # name, status, and the recorded result text (cut, labelled,
    # attributed to this audit id). A status of 'ok' is not proof; the
    # result is what a reviewer reads, and the index is what a required
    # test names when it requires the call by position.

    calls = [{"index": call.get("index"), "tool": call.get("tool"),
              "status": call.get("status"), "result": call.get("result")}
             for call in calls_record.get("calls") or ()
             if isinstance(call, dict)]

    # The worker's own final text of this turn, from the SAME audit's
    # transcript: what the model last said, read by the exact audit id.
    # It is a claim, never proof -- a reviewer sees it labelled as such,
    # and no predicate reads it. An audit that records no assistant text
    # leaves this None; that is not incomplete evidence, just nothing
    # the worker said.

    assistant_texts = [_message_text(message_.get("content"))
                       for message_ in entry_record.get("conversation") or ()
                       if isinstance(message_, dict)
                       and message_.get("role") == "assistant"]
    assistant_text = assistant_texts[-1] if assistant_texts else None

    return Evidence(session=session, console=body, tool_calls=tuple(calls),
                    audit_session=audit_id, task_id=task_id,
                    request=matching[0], turn_outcome=outcome,
                    turn_reason=reason,
                    complete=complete, truncated=truncated,
                    assistant_text=assistant_text)


class Reviewer:
    """The interface a later configured evaluator will fill in.

    A reviewer is any callable taking (plan, item, evidence) and returning
    a structured verdict -- {"verdict": "pass"|"fail"|"ambiguous", ...} --
    or raising. Ambiguous, malformed or failed reviews are handled
    conservatively here: the item goes to the operator, never to 'passed'.
    The MVP ships without one; the default review is the predicate plus the
    operator's own --review.
    """

    def __init__(self, evaluate=None):
        self.evaluate = evaluate

    def verdict(self, plan, item, evidence):
        if self.evaluate is None:
            return None

        try:
            verdict = self.evaluate(plan, item, evidence)
        except Exception as exc:
            # A failed evaluator is not a pass and not a fail: the operator
            # decides. The exception is named in the journal by type only.
            return {"verdict": "ambiguous", "reviewer": "error",
                    "error_type": type(exc).__name__}

        if (not isinstance(verdict, dict)
                or verdict.get("verdict") not in ("pass", "fail", "ambiguous")):
            return {"verdict": "ambiguous", "reviewer": "malformed"}

        return verdict


class Supervisor:
    """The deterministic controller over one operator-authored plan."""

    def __init__(self, client, journal, plan, *, reviewer=None, repair=None,
                 clock=time.time,
                 sleep=time.sleep, poll_seconds=5, log=None):
        self.client = client
        self.journal = journal
        self.plan = plan
        self.fingerprint = plan_fingerprint(plan)
        self.reviewer = reviewer or Reviewer()

        # The bounded-recovery repair callback (SUP-GPT-02c1): a callable
        # taking (plan, item, evidence, attempt) and returning the
        # corrective instruction for this exact item, None to decline, or
        # raising. Model output is untrusted data: the text it returns is
        # appended to the operator's own item message under a marker and
        # is bounded here; it never changes the objective, the acceptance
        # predicate, the requirements or the tool budget, and the
        # controller never executes a command on its authority. Default
        # None: no plan, no callback, no retry -- the pre-recovery
        # behavior, strictly.

        self.repair = repair

        self._clock = clock
        self._sleep = sleep
        self.poll_seconds = max(1.0, float(poll_seconds))
        self.log = log if log is not None else (lambda event: None)
        self.state = self._load_or_start()

    # ── durable state ──

    def _load_or_start(self):
        persisted = self.journal.load()

        if persisted is None:
            fresh = {"schema_version": SCHEMA_VERSION,
                     "plan_fingerprint": self.fingerprint,
                     "controller": CTRL_IDLE,
                     "session": self.plan["session"],
                     "stop_reason": None,
                     "items": [{"index": index, "id": self._item_id(index),
                                "state": ITEM_READY, "turn": None,
                                "dispatched_at": None, "finished_at": None,
                                "verdict": None}
                               for index in range(len(self.plan["items"]))]}
            self.journal.save(fresh)
            self.journal.record({"event": "plan_loaded",
                                 "fingerprint": self.fingerprint,
                                 "items": len(fresh["items"])})

            return fresh

        if persisted.get("plan_fingerprint") != self.fingerprint:
            raise SupervisorError(
                "the state directory holds a different plan: clear it, or run "
                "the plan it was started with")

        items = persisted.get("items") or []

        if len(items) != len(self.plan["items"]):
            raise SupervisorError(
                "the state directory holds a plan of a different length: "
                "clear it, or run the plan it was started with")

        # A persisted 'intent' is the case the MVP refuses to guess at: the
        # send may or may not have reached the worker, and a resend would
        # be a second dispatch of one item. The run blocks for the
        # operator; the record of it is made once, on the first load that
        # sees it, and a later load of the same blocked state stays quiet.

        for item in items:
            if item.get("state") == ITEM_INTENT and not item.get("blocked_noted"):
                item["blocked_noted"] = True
                persisted["controller"] = CTRL_BLOCKED
                persisted["stop_reason"] = STOP_UNRECONCILABLE
                self.journal.save(persisted)
                self.journal.record({"event": "unreconcilable_intent",
                                     "item": item.get("id"), "at": self._clock()})

        return persisted

    @staticmethod
    def _item_id(index):
        # Stable across restarts: the position in the operator's plan fixes
        # it, so the journal and any later wiring name the same work item.
        return f"item-{index + 1:04d}"

    def _open_item(self):
        """The item currently in flight, if any.

        One item is dispatched at a time: while any item sits between
        'intent' and 'review', no other item may be dispatched, however
        early in the plan a 'ready' one sits.
        """
        for item in self.state["items"]:
            if item["state"] in (ITEM_INTENT, ITEM_SUBMITTED, ITEM_RUNNING,
                                 ITEM_REVIEW):
                return item

        return None

    def _next_ready(self):
        for item in self.state["items"]:
            if item["state"] == ITEM_READY:
                return item

        return None

    def _save(self, **changes):
        self.state.update(changes)
        self.journal.save(self.state)

    def _transition(self, item, state, **extra):
        item.update({"state": state, **extra})
        self.journal.save(self.state)

        # The journal names ids, states and counts -- never the baseline's
        # cursors or audit ids, which live in state.json only, never the
        # body of a verdict (a model's rationale may quote evidence), and
        # never the text of a message or a corrective instruction: the
        # journal keeps the decision and its short reason only.

        journal = {"event": "item_state", "item": item["id"], "state": state,
                   "at": self._clock()}

        for key, value in extra.items():
            if key in ("baseline", "attempts", "dispatched_message",
                       "repair_instruction"):
                continue

            if key == "verdict" and isinstance(value, dict):
                journal[key] = {entry: value.get(entry)
                                for entry in ("verdict", "reviewer", "reason")
                                if value.get(entry) is not None}
            else:
                journal[key] = value

        self.journal.record(journal)

    def _park(self, reason):
        """The run ends for the operator: blocked, durably, with a reason."""
        self._save(controller=CTRL_BLOCKED, stop_reason=reason)
        self.journal.record({"event": "blocked", "reason": reason,
                             "at": self._clock()})

    # ── the run ──

    def status(self):
        return {"controller": self.state["controller"],
                "plan_fingerprint": self.fingerprint[:16],
                "session": self.state["session"],
                "stop_reason": self.state.get("stop_reason"),
                "items": [{"id": item["id"], "state": item["state"],
                           "turn": item.get("turn"),
                           "expected_turn": item.get("expected_turn")}
                          for item in self.state["items"]]}

    def step(self):
        """Advance the state machine by one decision; True when it moved.

        One call is one transition, never a whole item: dispatch, then wait,
        then review, then the next item. The caller decides how often to
        call it (one step from the CLI, a bounded poll in --run).
        """
        controller = self.state["controller"]

        if controller in (CTRL_STOPPED, CTRL_BLOCKED, CTRL_DONE, CTRL_WAITING):
            return False

        # The item in flight first: a 'ready' item behind it waits, so one
        # item is ever dispatched at a time.

        item = self._open_item() or self._next_ready()

        if item is None:
            self._save(controller=CTRL_DONE)
            self.journal.record({"event": "plan_complete", "at": self._clock()})

            return True

        state = item["state"]

        if state == ITEM_READY:
            return self._dispatch(item)

        if state == ITEM_INTENT:
            # Reached only when a previous run died between the durable
            # intent and the send's acknowledgement. The send may or may
            # not have happened; the MVP does not resend and does not
            # guess: BLOCKED, for the operator.

            self._save(controller=CTRL_BLOCKED, stop_reason=STOP_UNRECONCILABLE)
            self.journal.record({"event": "blocked", "item": item["id"],
                                 "reason": STOP_UNRECONCILABLE,
                                 "at": self._clock()})

            return True

        if state == ITEM_SUBMITTED:
            return self._confirm_submitted(item)

        if state == ITEM_RUNNING:
            return self._await_turn(item)

        if state == ITEM_REVIEW:
            return self._review(item)

        # passed/failed/blocked: not the open item's business; _open_item
        # skips them, so this is unreachable in a consistent state.

        return False

    def _dispatch(self, item):
        """The one and only send of one item: baseline, intent, then the send.

        The durable baseline is captured and written BEFORE the intent, so
        the post-turn verification always has the pre-dispatch state to
        compare against -- the console cursor, the turn counter, the audit
        ids known. The durable intent is written BEFORE the send. A crash
        between the intent and the send's acknowledgement leaves the item
        in 'intent', which a restart refuses to resend (see step()): this
        is the conservative side of the only ambiguity this design has.
        """
        index = item["index"]
        entry = self.plan["items"][index]

        try:
            baseline = capture_baseline(self.client, self.state["session"])
        except bridge_watch.BridgeUnreachable as exc:
            self.journal.record({"event": "bridge_unreachable",
                                 "item": item["id"], "at": self._clock()})
            self._park("bridge_unreachable")

            return True
        except SupervisorError as exc:
            # The worker is not dispatchable: running, exited or gone.
            # The run parks for the operator; the item is not dispatched
            # into a turn that belongs to someone else's work.

            self.journal.record({"event": "baseline_failed", "item": item["id"],
                                 "at": self._clock()})

            if "exited" in str(exc):
                self._transition(item, ITEM_BLOCKED, reason=REASON_WORKER_EXITED)
                self._park(REASON_WORKER_EXITED)
            else:
                self._park("worker_not_idle")

            return True
        except (bridge_watch.WatchError, OSError, ValueError) as exc:
            self.journal.record({"event": "baseline_failed", "item": item["id"],
                                 "error_type": type(exc).__name__,
                                 "at": self._clock()})
            self._park(f"baseline_failed:{type(exc).__name__}")

            return True

        # One durable intent transition per dispatch: the baseline, the
        # attempt bookkeeping of the bounded recovery (SUP-GPT-02c1) and
        # the exact submission identity are on disk before the send, and
        # the count moves with them in one atomic save. A crash after
        # this point still leaves an unreconcilable intent -- the count
        # never becomes a licence to resend. The prior attempt's metadata
        # and verdict stay in item["attempts"], never overwritten. The
        # message re-sent on a retry carries the authorized corrective
        # instruction and is recorded here exactly as sent, so the
        # review correlates the audit against the ACTUAL submission.

        # A retry-ready item is dispatchable only when its authorization
        # is consistent: one authorized corrective instruction, for the
        # attempt that just failed, with a remaining budget for the
        # attempt it authorizes. Anything else -- an unauthorized retry,
        # an exhausted count, an instruction with no record of
        # authorizing it -- fails closed BEFORE the send. The first
        # dispatch of an item (no authorization yet) needs none of this.

        authorized = item.get("repair_for_attempt")

        if authorized is not None:
            attempts_before = item.get("attempts") or ()
            instruction = item.get("repair_instruction")
            max_attempts = int(entry.get("max_attempts") or 1)

            if (not isinstance(instruction, str) or not instruction.strip()
                    or authorized != len(attempts_before)
                    or len(attempts_before) >= max_attempts):
                self.journal.record({
                    "event": "dispatch_refused", "item": item["id"],
                    "reason": "unauthorized_retry", "at": self._clock()})
                self._transition(item, ITEM_FAILED,
                                 verdict={"kind": "recovery",
                                          "result": STOP_REPAIR_UNUSABLE,
                                          "attempt": len(attempts_before)})
                self._park(STOP_REPAIR_UNUSABLE)

                return True

        attempts = [dict(record) for record in item.get("attempts") or ()]
        message = item.get("dispatched_message") or dispatched_message(entry)

        if any(record.get("message_sha256") == _message_sha256(message)
               for record in attempts):
            # The same text twice: a re-authorization whose instruction
            # did not actually change anything is never dispatched again.

            self.journal.record({
                "event": "dispatch_refused", "item": item["id"],
                "reason": "duplicate_submission", "at": self._clock()})
            self._transition(item, ITEM_FAILED,
                             verdict={"kind": "recovery",
                                      "result": STOP_REPAIR_UNUSABLE,
                                      "attempt": len(attempts)})
            self._park(STOP_REPAIR_UNUSABLE)

            return True

        attempts.append({"n": len(attempts) + 1,
                         "message_sha256": _message_sha256(message),
                         "dispatched_at": self._clock()})

        self._transition(item, ITEM_INTENT, dispatched_at=self._clock(),
                         baseline=baseline.as_dict(),
                         attempts=attempts,
                         attempt=len(attempts),
                         dispatched_message=message)
        self.log({"event": "dispatch", "item": item["id"]})

        try:
            result = self.client.call("send", {
                "session": self.state["session"],
                "message": message,
                "wait_seconds": 0})
        except bridge_watch.BridgeUnreachable:
            # The send may not have left. The intent stays; a restart, or
            # the next step, finds it unreconcilable and blocks. This is
            # deliberate: resending after an ambiguous acknowledgement is
            # exactly what the supervisor must not do.

            self.journal.record({"event": "send_unconfirmed", "item": item["id"],
                                 "reason": "bridge_unreachable",
                                 "at": self._clock()})
            self._park(STOP_UNRECONCILABLE)

            return True
        except (bridge_watch.WatchError, OSError, ValueError) as exc:
            self.journal.record({"event": "send_failed", "item": item["id"],
                                 "error_type": type(exc).__name__,
                                 "at": self._clock()})
            self._park(f"send_failed:{type(exc).__name__}")

            return True

        if str(result.get("state") or "").startswith("exited"):
            # The worker was gone before the send: the item is blocked, not
            # failed -- the operator decides whether the plan still applies.

            self._transition(item, ITEM_BLOCKED, reason=REASON_WORKER_EXITED)
            self._park(REASON_WORKER_EXITED)

            return True

        # The turn counter is verified at review, not here: the send's
        # answer carries no counter (list_sessions does), and the baseline
        # is the durable record of what was expected.

        self._transition(item, ITEM_SUBMITTED,
                         expected_turn=baseline.messages_sent + 1)
        self._save(controller=CTRL_RUNNING)

        return True

    def _confirm_submitted(self, item):
        """After an acknowledged send, watch the session until the turn ends.

        The send waited no seconds, so the session may already be idle:
        the turn is over before this first look, and 'submitted' goes
        straight to 'review'. Only a session still running becomes
        'running', to be polled by _await_turn.
        """
        try:
            page = self.client.call("wait", {"session": self.state["session"],
                                             "cursor": 0,
                                             "wait_seconds": min(self.poll_seconds,
                                                                 MAX_POLL_SECONDS)})
        except bridge_watch.BridgeUnreachable:
            self.journal.record({"event": "bridge_unreachable",
                                 "item": item["id"], "at": self._clock()})
            self._sleep(min(30.0, self.poll_seconds * 2))

            return False

        state = str(page.get("state") or "")

        if state.startswith("exited"):
            self._transition(item, ITEM_BLOCKED, reason=REASON_WORKER_EXITED)
            self._park(REASON_WORKER_EXITED)

            return True

        if state == "idle":
            self._transition(item, ITEM_REVIEW, finished_at=self._clock())

            return True

        self._transition(item, ITEM_RUNNING)

        return True

    def _await_turn(self, item):
        try:
            page = self.client.call("wait", {"session": self.state["session"],
                                             "cursor": 0,
                                             "wait_seconds": min(self.poll_seconds,
                                                                 MAX_POLL_SECONDS)})
        except bridge_watch.BridgeUnreachable:
            self.journal.record({"event": "bridge_unreachable",
                                 "item": item["id"], "at": self._clock()})
            self._sleep(min(30.0, self.poll_seconds * 2))

            return False

        state = str(page.get("state") or "")

        if state.startswith("exited"):
            self._transition(item, ITEM_BLOCKED, reason=REASON_WORKER_EXITED)
            self._park(REASON_WORKER_EXITED)

            return True

        if state == "idle":
            self._transition(item, ITEM_REVIEW, finished_at=self._clock())

            return True

        return False

    def _recovery_enabled(self, item):
        """The operator opted this item in AND configured a repair.

        Both, never one: without the callback the max_attempts bound is
        inert (the plan validator refuses >1 with no callback at all),
        and without the opt-in the callback is never consulted. An old
        persisted state without attempt fields reads as 'no opt-in':
        the pre-recovery behavior, strictly.
        """
        if self.repair is None:
            return False

        entry = self.plan["items"][item["index"]]

        return int(entry.get("max_attempts") or 1) > 1

    def _collect_evidence(self, item, entry):
        """The evidence of the dispatch that actually went out.

        A retry carries the authorized corrective instruction appended to
        the operator's own text, and the audit records THAT text as the
        turn's request: the correlation is against the exact submission
        identity stored at the dispatch (state.json), never against the
        plan's original message alone. Only a recovery-enabled item with
        an attributable abnormal ending collected under the opt-in
        (SUP-GPT-02b) may read past REASON_COMPLETED here -- and only to
        request a bounded repair, never to pass.
        """
        message = item.get("dispatched_message") or entry["message"]

        # The opt-in is the item's, not the attempt count's (SUP-GPT-02c1
        # defect fix): the FIRST known abnormal failure of an explicitly
        # opted-in item must be collectable, or the feature could never
        # recover it. Default plans stay strict: _recovery_enabled is
        # False without both the plan opt-in and the configured callback.

        allow = self._recovery_enabled(item)

        return collect_evidence(self.client, self.state["session"],
                                Baseline.from_dict(item["baseline"]),
                                message, allow_attributed_abnormal=allow)

    def _record_failure(self, item, evidence, cause, **verdict):
        """The failed attempt is durably recorded before anything else.

        Its explicit failure cause -- the actual verdict or the failed
        required check -- and its evidence identifiers go into the
        attempt history (state.json only), never overwritten by a later
        attempt, so a retry decision and an operator reading the state
        both see what each dispatch ended with.
        """
        record = {"n": int(item.get("attempt") or len(item.get("attempts") or ()) or 1),
                  "cause": cause, "ended_at": self._clock(),
                  "evidence": evidence.as_dict() if evidence else None}

        attempts = [dict(existing) for existing in item.get("attempts") or ()]

        for existing in attempts:
            if existing.get("n") == record["n"]:
                existing.update(record)
                break
        else:
            attempts.append(record)

        item["attempts"] = attempts
        item["evidence"] = evidence.as_dict() if evidence else None
        item["failure"] = cause

    def _repair_attempt(self, item, entry, evidence, cause=REASON_ITEM_FAILED):
        """One bounded, durable recovery decision; True when it moved.

        Eligibility is narrow and deterministic: the item opted in
        (max_attempts > 1), a repair callback is configured, and the
        failure is a KNOWN attributable one -- a fully attributed
        abnormal idle termination in RECOVERABLE_REASONS, or a completed
        turn the reviewer failed (or a completed turn whose mandatory
        acceptance evidence failed). Every other ending -- missing,
        ambiguous, stale, unknown, interrupted, an unavailable or
        ambiguous reviewer -- has already raised or parked upstream and
        never reaches here. The failed attempt's evidence and verdict
        are retained in the attempt history; the corrective instruction
        lives in state.json only, never the journal.
        """
        max_attempts = int(entry.get("max_attempts") or 1)
        used = int(item.get("attempt") or 1)
        reason = evidence.turn_reason

        self._record_failure(item, evidence, cause)

        def stop(result, park_reason, **extra):
            self._transition(item, ITEM_FAILED,
                             verdict={"kind": "recovery", "result": result,
                                      "attempt": used, **extra},
                             evidence=evidence.as_dict())
            self.journal.record({"event": f"recovery_stopped",
                                 "item": item["id"], "result": result,
                                 "attempt": used, "at": self._clock()})
            self._park(park_reason)

            return True

        if reason not in RECOVERABLE_REASONS | {REASON_COMPLETED}:
            # Not a recoverable known failure (should be unreachable:
            # such a raise never returns evidence): stop cleanly,
            # evidence kept.

            return stop(STOP_REPAIR_UNUSABLE, REASON_ITEM_FAILED)

        if used >= max_attempts:
            return stop(STOP_REPAIR_EXHAUSTED, REASON_ITEM_FAILED)

        try:
            instruction = self.repair(self.plan, entry,
                                      evidence.for_review(), used + 1)
        except Exception as exc:
            # A failed repair is not a pass and not a retry: the operator
            # decides. The exception is named by type only.

            return stop(STOP_REPAIR_UNAVAILABLE, STOP_REPAIR_UNAVAILABLE,
                        error_type=type(exc).__name__)

        if (not isinstance(instruction, str) or not instruction.strip()
                or len(instruction) > MAX_REPAIR_CHARS):
            return stop(STOP_REPAIR_UNUSABLE, STOP_REPAIR_UNUSABLE)

        message = (f"{dispatched_message(entry)}\n\n{REPAIR_MARK}\n{instruction}")

        if any(record.get("message_sha256") == _message_sha256(message)
               for record in item.get("attempts") or ()):
            # An identical correction of an identical submission is a
            # duplicate, not a repair: stop, do not re-dispatch.

            return stop(STOP_REPAIR_UNUSABLE, STOP_REPAIR_UNUSABLE)

        # The retry transition: EVERY retry field -- the exact corrected
        # submission text, the attempt it repairs, the failed attempt's
        # verdict and evidence identifiers, the correction's hash -- is
        # set BEFORE the single durable READY transition, in that one
        # atomic save. A crash in between cannot dispatch the old
        # message: the READY state only ever appears with its full
        # authorization already on disk. A restart that finds the item
        # here resumes the attempt without re-calling repair. The
        # instruction is untrusted data appended to the operator's own
        # text under its marker; the objective, acceptance, requirements
        # and budget are the plan's and do not change.

        self._transition(item, ITEM_READY,
                         verdict={"kind": "recovery",
                                  "result": "retry_authorized",
                                  "attempt": used,
                                  "instruction_sha256":
                                      _message_sha256(instruction),
                                  "evidence": evidence.as_dict()},
                         evidence=evidence.as_dict(),
                         repair_instruction=instruction,
                         repair_for_attempt=used,
                         dispatched_message=message)

        # The journal names ids and counts only -- never the correction's
        # text, never the evidence body (SUP-GPT-02c1 defect fix): _transition
        # already drops the message and the verdict body; the event below
        # adds the authorized attempt numbers.

        self.journal.record({"event": "repair_authorized",
                             "item": item["id"], "attempt": used,
                             "next_attempt": used + 1,
                             "at": self._clock()})

        return True

    def _review(self, item):
        """The finished turn is judged -- by the predicate, the evaluator,
        or not at all until the operator says so.

        The evidence is collected first, attributed to exactly this turn
        (collect_evidence), and anything that cannot be attributed blocks
        the item: missing, ambiguous, incomplete, malformed or interrupted
        evidence is never a pass. A 'manual' predicate, an ambiguous or
        malformed verdict, and an evaluator that failed all end the same
        way: the run parks in CTRL_WAITING and the operator reviews with
        `--review`. Idle alone is never a validated turn, and no worker
        output is authority.
        """
        entry = self.plan["items"][item["index"]]
        predicate = entry.get("accepts") or {}
        baseline = Baseline.from_dict(item["baseline"]) if item.get("baseline") else None

        if baseline is None:
            self._transition(item, ITEM_BLOCKED, reason=REASON_TURN_UNVERIFIED)
            self._park(REASON_TURN_UNVERIFIED)

            return True

        try:
            evidence = self._collect_evidence(item, entry)
        except IncompleteEvidence as exc:
            self.journal.record({"event": "evidence_incomplete",
                                 "item": item["id"], "reason": str(exc),
                                 "at": self._clock()})
            # Missing, stale, unknown, interrupted, externally-sent or
            # incomplete evidence raised here for every item, including a
            # recovery-enabled one: uncertain dispatch is never retried
            # and the repair callback is never invoked. The item blocks.

            self._transition(item, ITEM_BLOCKED,
                             reason=REASON_EVIDENCE_UNATTRIBUTABLE)
            self._save(controller=CTRL_BLOCKED,
                       stop_reason=REASON_EVIDENCE_UNATTRIBUTABLE)

            return True
        except (bridge_watch.WatchError, OSError, ValueError) as exc:
            self.journal.record({"event": "evidence_unreadable",
                                 "item": item["id"],
                                 "error_type": type(exc).__name__,
                                 "at": self._clock()})
            self._transition(item, ITEM_BLOCKED, reason=REASON_EVIDENCE_UNREADABLE)
            self._save(controller=CTRL_BLOCKED,
                       stop_reason=REASON_EVIDENCE_UNREADABLE)

            return True

        reason = evidence.turn_reason

        # Before any evaluator, predicate or manual path (SUP-GPT-02c1
        # defect fix): a turn that did not end completed never passes,
        # whatever a reviewer later says. A KNOWN attributable abnormal
        # ending of an explicitly opted-in item may request one bounded
        # repair; every other abnormal reason fails the item here, and
        # the repair callback is never invoked for it.

        if reason != REASON_COMPLETED:
            if reason in RECOVERABLE_REASONS and self._recovery_enabled(item):
                return self._repair_attempt(item, entry, evidence,
                                            cause=f"turn_{reason}")

            self.journal.record({
                "event": "item_failed", "item": item["id"],
                "reason": reason or "reason_absent", "at": self._clock()})
            self._record_failure(item, evidence,
                                 f"turn_{reason}" if reason else "turn_reason_absent")
            self._transition(item, ITEM_FAILED,
                             verdict={"kind": "recovery",
                                      "result": STOP_REPAIR_UNUSABLE,
                                      "turn_reason": reason,
                                      "attempt": int(item.get("attempt") or 1)},
                             evidence=evidence.as_dict())
            self._park(REASON_ITEM_FAILED)

            return True

        verdict = self.reviewer.verdict(self.plan, entry, evidence.for_review())
        decision = verdict.get("verdict") if verdict else None

        # The plan's explicit required-test evidence, checked before any
        # verdict is honoured (SUP-03). A required terminal test that the
        # turn's recorded calls do not show as run-and-exited-0 fails the
        # item whatever the reviewer said: a model's pass citing a tool
        # name is not proof of a test that passed, and a nonzero, missing,
        # malformed, truncated or unrecorded exit code is never a pass.

        requires = required_test_plan_entry(entry)

        if requires is not None:
            required = recorded_exit_evidence(evidence.tool_calls, requires)

            if required != "pass":
                self.journal.record({
                    "event": "required_test_failed", "item": item["id"],
                    "at": self._clock()})

                # The mandatory acceptance evidence failed on a fully
                # attributed completed turn: an explicitly opted-in item
                # with a configured repair may request one scoped retry
                # (SUP-GPT-02c1); the failed check is the recorded
                # cause. Missing or ambiguous evidence never reaches
                # here -- collect_evidence already raised above.

                if self._recovery_enabled(item):
                    return self._repair_attempt(
                        item, entry, evidence,
                        cause=f"required_test_{required}")

                self._record_failure(item, evidence,
                                     f"required_test_{required}")
                self._transition(item, ITEM_FAILED,
                                 verdict={"kind": "required_test",
                                          "result": required},
                                 evidence=evidence.as_dict())
                self._park(REASON_ITEM_FAILED)

                return True

        if decision == "pass":
            self._transition(item, ITEM_PASSED, verdict=verdict,
                             evidence=evidence.as_dict())
            self.log({"event": "item_passed", "item": item["id"]})

            return True

        if decision == "fail":
            self.journal.record({"event": "item_failed", "item": item["id"],
                                 "at": self._clock()})
            # A failed item is retried only on the operator's explicit
            # opt-in and with a configured repair (SUP-GPT-02c1): the
            # completed turn is a known attributable failure, one scoped
            # repair may be authorized, and without either the run ends
            # here, blocked, with the item's evidence retained.

            if self._recovery_enabled(item):
                return self._repair_attempt(item, entry, evidence,
                                            cause="reviewer_fail")

            self._record_failure(item, evidence, "reviewer_fail")
            self._transition(item, ITEM_FAILED, verdict=verdict,
                             evidence=evidence.as_dict())
            self._park(REASON_ITEM_FAILED)

            return True

        if decision == "ambiguous":
            # An uncertain engineering verdict is not a pass. With a fully
            # attributed, complete turn and an explicitly enabled repair
            # policy, let the repair architect resolve the uncertainty.
            # Missing/ambiguous attribution still blocks upstream.
            if (self._recovery_enabled(item) and evidence.complete
                    and not evidence.truncated and predicate.get("kind") != "manual"
                    and int(item.get("attempt") or 1) < int(entry.get("max_attempts") or 1)):
                self.journal.record({"event": "reviewer_ambiguous",
                                     "item": item["id"], "at": self._clock()})
                return self._repair_attempt(item, entry, evidence,
                                            cause="reviewer_ambiguous")

            # Otherwise the operator decides, with the verdict retained.
            item["verdict"] = {"kind": "reviewer", "state": "awaiting_operator",
                               "verdict": verdict}
            self.journal.save(self.state)
            self.journal.record({"event": "awaiting_operator", "item": item["id"],
                                 "at": self._clock()})
            self._save(controller=CTRL_WAITING)

            return True

        # No evaluator answered: the plan's own predicate decides, and a
        # 'manual' predicate is the operator's to decide.

        if predicate.get("kind") == "manual":
            item["verdict"] = {"kind": "manual", "state": "awaiting_operator"}
            self.journal.save(self.state)
            self.journal.record({"event": "awaiting_operator", "item": item["id"],
                                 "at": self._clock()})
            self._save(controller=CTRL_WAITING)

            return True

        try:
            decision = judge(predicate, {"console": evidence.console,
                                          "tool_calls": evidence.tool_calls,
                                          "complete": evidence.complete,
                                          "audit_found": evidence.audit_session is not None})
        except IncompleteEvidence as exc:
            self.journal.record({"event": "evidence_incomplete",
                                 "item": item["id"], "reason": str(exc),
                                 "at": self._clock()})
            self._transition(item, ITEM_BLOCKED,
                             reason=REASON_EVIDENCE_INCOMPLETE)
            self._save(controller=CTRL_BLOCKED,
                       stop_reason=REASON_EVIDENCE_INCOMPLETE)

            return True

        if decision is True:
            self._transition(item, ITEM_PASSED, verdict=True,
                             evidence=evidence.as_dict())
            self.log({"event": "item_passed", "item": item["id"]})
        else:
            self._transition(item, ITEM_FAILED, verdict=False,
                             evidence=evidence.as_dict())
            self.journal.record({"event": "item_failed", "item": item["id"],
                                 "at": self._clock()})
            self._park(REASON_ITEM_FAILED)

        return True

    def run(self, *, max_steps=None, stop_when=None):
        """Bounded polling: step until the run ends (see RUN_ENDS).

        Never a busy loop: each wait is bounded by poll_seconds, and an
        unreachable bridge backs off. `stop_when` is checked before every
        step and is the operator's way to stop the run (it returns truthy
        to end the run with an explicit operator stop).
        """
        steps = 0

        while True:
            if stop_when is not None and stop_when():
                self.stop(STOP_OPERATOR)

                return self.state["controller"]

            if self.state["controller"] in RUN_ENDS:
                return self.state["controller"]

            moved = self.step()

            steps += 1

            if not moved:
                self._sleep(self.poll_seconds)

            if max_steps is not None and steps >= max_steps:
                return self.state["controller"]

    def stop(self, reason=STOP_OPERATOR):
        """The operator's explicit stop: durable, and never overwritten."""
        self._save(controller=CTRL_STOPPED, stop_reason=reason)
        self.journal.record({"event": "stopped", "reason": reason,
                             "at": self._clock()})

    def review(self, accept):
        """The operator's judgement on the item waiting for one."""
        waiting = [item for item in self.state["items"]
                   if isinstance(item.get("verdict"), dict)
                   and item["verdict"].get("state") == "awaiting_operator"
                   and item["state"] == ITEM_REVIEW]

        if not waiting:
            raise SupervisorError("no item awaits the operator's review")

        item = waiting[0]
        state = ITEM_PASSED if accept else ITEM_FAILED
        self._transition(item, state,
                         verdict={"kind": "manual",
                                  "state": "accepted" if accept else "refused",
                                  "by": "operator"})
        self.log({"event": "operator_review", "item": item["id"],
                  "accept": bool(accept)})

        # The run resumes: the next ready item follows, or the plan is done.
        self._save(controller=CTRL_RUNNING)

        return item["id"]


class BridgeClient(bridge_watch.Client):
    """The bridge client with the one write the supervisor makes.

    bridge_watch.Client is read-only by design; the supervisor needs
    'send' and 'wait' as well. Everything else -- the endpoint, the token,
    the error taxonomy -- is its own, unchanged.
    """

    def call(self, name, arguments):
        if name not in ("send", "wait"):
            return super().call(name, arguments)

        body = json.dumps({
            "jsonrpc": "2.0", "id": 1, "method": "tools/call",
            "params": {"name": name, "arguments": arguments, "_meta": {
                "io.modelcontextprotocol/protocolVersion": PROTOCOL,
                "io.modelcontextprotocol/clientInfo": {"name": "spear-supervisor",
                                                       "version": "1"},
                "io.modelcontextprotocol/clientCapabilities": {}}}}).encode()
        request = urllib.request.Request(self.url, data=body, method="POST", headers={
            "Authorization": f"Bearer {self._token}",
            "Content-Type": "application/json",
            "Accept": "application/json, text/event-stream",
            "MCP-Protocol-Version": PROTOCOL, "Mcp-Method": "tools/call",
            "Mcp-Name": name})

        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                reply = json.loads(response.read())
        except urllib.error.HTTPError as exc:
            kind = bridge_watch.BridgeUnreachable if exc.code >= 500 \
                else bridge_watch.WatchError
            raise kind(f"the bridge answered HTTP {exc.code}"
                       + (" (wrong token?)" if exc.code in (401, 403) else "")) \
                from exc
        except (urllib.error.URLError, OSError) as exc:
            raise bridge_watch.BridgeUnreachable(
                f"no bridge at {self.url} "
                f"({getattr(exc, 'reason', exc)}): spear-connect status") from exc
        except ValueError:
            raise bridge_watch.WatchError("the bridge's answer is not JSON")

        if "error" in reply:
            raise bridge_watch.WatchError(
                f"bridge error: {reply['error'].get('message')}")

        result = reply.get("result") or {}
        text = "".join(item.get("text", "") for item in result.get("content") or ())

        if result.get("isError"):
            raise bridge_watch.WatchError(text)

        return json.loads(text)


def render_status(status):
    lines = [f"controller  {status['controller']}"
             + (f" ({status['stop_reason']})" if status.get("stop_reason") else ""),
             f"plan        {status['plan_fingerprint']}",
             f"session     {status['session']}"]

    for item in status["items"]:
        lines.append(f"  {item['id']}  {item['state']}"
                     + (f"  turn {item['turn']}" if item.get("turn") else "")
                     + (f"  expected turn {item['expected_turn']}"
                        if item.get("expected_turn") else ""))

    return "\n".join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(
        prog="spear-supervisor",
        description="Drive an operator-authored plan over a bridge-driven "
                    "SPEAR session, one authorized item at a time.")

    # A SIGTERM is the launcher's (or an operator's) ask to end: the run is
    # durable, so the ask is recorded as an explicit operator stop and the
    # process ends cleanly, instead of being killed mid-step. The flag is
    # checked before every step of run(), and the raise ends a blocking
    # wait at once. A Ctrl-C (SIGINT) keeps its own meaning: interrupted,
    # resumable, not a stop.

    requested = []

    def _request_stop(_signum, _frame):
        # The ask is recorded so run() ends with a durable operator stop;
        # the raise only breaks a blocking wait, it is not the stop itself.

        requested.append(_signum)

    try:
        signal.signal(signal.SIGTERM, _request_stop)
    except (ValueError, OSError):
        pass  # not the main thread, or no signal here: the run stays manual

    parser.add_argument("plan", help="the operator's plan JSON document")
    parser.add_argument("--state-dir",
                        default=os.environ.get("SPEAR_STATE_DIR", "/state"))
    parser.add_argument("--url", default=os.environ.get("SPEAR_BRIDGE_URL",
                                                        bridge_watch.DEFAULT_URL))
    parser.add_argument("--interval", type=float, default=5.0,
                        help="seconds between polls in --run")
    parser.add_argument("--step", action="store_true",
                        help="advance the state machine by one transition, then stop")
    parser.add_argument("--run", action="store_true",
                        help="run to done or blocked, with bounded polling")
    parser.add_argument("--status", action="store_true",
                        help="print the persisted state and exit")
    parser.add_argument("--journal", action="store_true",
                        help="print the step journal and exit")
    parser.add_argument("--review", choices=("accept", "refuse"),
                        help="the operator's verdict on the item awaiting review")
    parser.add_argument("--reviewer", choices=("predicate", "local", "openai"),
                        default="predicate",
                        help="who judges a finished turn: the plan's own "
                             "predicate (default), the local model at "
                             "--api-base (SPEAR_API_BASE), or the OpenAI "
                             "API with an operator-configured key "
                             "(SPEAR_SUPERVISOR_OPENAI_API_KEY -- transmits "
                             "the selected evidence to OpenAI, separate "
                             "API usage); an unavailable review parks the "
                             "item for the operator")
    parser.add_argument("--api-base",
                        default=os.environ.get("SPEAR_API_BASE"),
                        help="the local OpenAI-compatible endpoint for "
                             "--reviewer local (default SPEAR_API_BASE)")
    parser.add_argument("--repair", choices=("local", "openai"),
                        help="the bounded-recovery repair architect for "
                             "opt-in items (max_attempts > 1): 'local' "
                             "asks the operator's own loopback endpoint "
                             "(--api-base / SPEAR_API_BASE, --model) for "
                             "one scoped corrective instruction per "
                             "eligible failure -- no credential, no cloud, "
                             "same explicit-model rules as --reviewer "
                             "local. 'openai' asks the explicitly "
                             "selected API provider "
                             "(SPEAR_SUPERVISOR_OPENAI_API_KEY in the "
                             "controller's environment, model via --model "
                             "or SPEAR_SUPERVISOR_OPENAI_MODEL; a minimal "
                             "redacted projection of the failed turn's "
                             "evidence is transmitted off the machine, "
                             "with separate API usage). Without it, or "
                             "for any item that did not opt in, no retry "
                             "is ever requested.")
    parser.add_argument("--model",
                        default=os.environ.get("SPEAR_MODEL_NAME")
                        or os.environ.get("SPEAR_SUPERVISOR_OPENAI_MODEL"),
                        help="the model the endpoint serves (--reviewer "
                             "local) or the model called against the API "
                             "(--reviewer openai: SPEAR_SUPERVISOR_OPENAI_"
                             "MODEL when not given)")
    parser.add_argument("--stop", action="store_true",
                        help="record an explicit operator stop")
    args = parser.parse_args(argv)

    state_dir = Path(args.state_dir) / "supervisor"
    journal = store.Journal(state_dir)

    try:
        plan = load_plan(args.plan)
    except PlanError as exc:
        sys.stderr.write(f"spear-supervisor: {exc}\n")

        return 2

    try:
        journal.acquire()
    except store.SupervisorLockError as exc:
        sys.stderr.write(f"spear-supervisor: {exc}\n")

        return 3

    lease = None

    try:
        if args.status:
            persisted = journal.load()

            if persisted is None:
                sys.stderr.write("spear-supervisor: no state yet; run --step or --run\n")

                return 1

            print(render_status({"controller": persisted["controller"],
                                 "plan_fingerprint": persisted["plan_fingerprint"][:16],
                                 "session": persisted["session"],
                                 "stop_reason": persisted.get("stop_reason"),
                                 "items": [{"id": item["id"], "state": item["state"],
                                            "turn": item.get("turn"),
                                            "expected_turn": item.get("expected_turn")}
                                           for item in persisted["items"]]}))

            return 0

        if args.journal:
            for event in journal.read_journal():
                print(json.dumps(event, ensure_ascii=False, sort_keys=True))

            return 0

        # The canonical per-worker lease: no second controller anywhere
        # on this machine dispatches to the same (bridge URL, session)
        # while one holds it. It does not exclude a manual bridge send or
        # a ChatGPT turn -- the baseline check catches those as an
        # unexpected turn. The read-only --status and --journal above do
        # not take it: inspection is not dispatch.

        lease = store.WorkerLease(LEASE_ROOT, args.url, plan["session"])

        try:
            lease.acquire()
        except store.SupervisorLockError as exc:
            sys.stderr.write(f"spear-supervisor: {exc}\n")

            return 3

        client = BridgeClient(args.url, bridge_watch.load_token(args.state_dir))
        reviewer = None

        if args.reviewer == "local":
            # The operator's choice, never a default: the local endpoint
            # the rest of SPEAR is configured with. No endpoint and no
            # fallback: an unavailable review parks the item.

            reviewer = Reviewer(
                evaluate=review.model_reviewer(api_base=args.api_base,
                                               model=args.model))

        if args.reviewer == "openai":
            # A separate, explicitly selected provider: the key is the
            # operator's own environment variable, read here and passed
            # to this one callable -- never to the plan, the journal or
            # the worker. A configuration without key or model is
            # refused before the run starts.

            reviewer = Reviewer(
                evaluate=review.openai_reviewer(
                    model=args.model,
                    api_key=os.environ.get(
                        "SPEAR_SUPERVISOR_OPENAI_API_KEY", "")))

        repair = None

        if args.repair == "local":
            # SUP-LOCAL-03: the local architect -- the operator's own
            # loopback endpoint and the explicitly named served model,
            # no credential, no cloud. Wiring is checked here: a
            # misconfiguration is refused before the run, never at the
            # first failure.

            repair = review.local_repairer(api_base=args.api_base,
                                           model=args.model)

        if args.repair == "openai":
            # The repair architect is a SEPARATE explicit choice from
            # the reviewer (SUP-GPT-02c2): same provider, same key and
            # model configuration, its own flag -- a reviewer without a
            # repair never retries, and a repair never reviews. The key
            # stays in this process's environment and is read here only.

            repair = review.openai_repairer(
                model=args.model,
                api_key=os.environ.get("SPEAR_SUPERVISOR_OPENAI_API_KEY",
                                       ""))

        supervisor = Supervisor(client, journal, plan, reviewer=reviewer,
                                repair=repair,
                                poll_seconds=args.interval)

        if args.review:
            try:
                print(supervisor.review(args.review == "accept"))
            except SupervisorError as exc:
                sys.stderr.write(f"spear-supervisor: {exc}\n")

                return 1

            return 0

        if args.stop:
            supervisor.stop()

            return 0

        if args.step:
            supervisor.step()
            print(render_status(supervisor.status()))

            return 0

        if args.run:
            # A SIGTERM asked for during the run ends it as a durable
            # operator stop: the ask is recorded, and run() ends with the
            # state the operator chose, not a half-finished step.

            controller = supervisor.run(stop_when=lambda: bool(requested))
            print(render_status(supervisor.status()))

            return 0 if controller in (CTRL_DONE, CTRL_STOPPED) else 1

        parser.error("nothing to do: give --status, --journal, --step, --run, "
                     "--review or --stop")
    except review.ReviewConfigError as exc:
        # The reviewer/architect configuration is not runnable (no key,
        # no model): refused before any call, by name, never a traceback.

        sys.stderr.write(f"spear-supervisor: {exc}\n")

        return 2
    except SupervisorError as exc:
        sys.stderr.write(f"spear-supervisor: {exc}\n")

        return 1
    except bridge_watch.BridgeUnreachable as exc:
        sys.stderr.write(f"spear-supervisor: {exc}\n")

        return 4
    except bridge_watch.WatchError as exc:
        sys.stderr.write(f"spear-supervisor: {exc}\n")

        return 1
    except KeyboardInterrupt:
        sys.stderr.write("spear-supervisor: interrupted (the run is durable; "
                         "resume with --run)\n")

        return 130
    finally:
        if lease is not None:
            lease.release()

        journal.release()

    return 0


if __name__ == "__main__":
    sys.exit(main())