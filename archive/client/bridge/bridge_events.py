"""Structured completion events for the sessions the ChatGPT bridge drives.

The bridge watches each session it starts: a turn it sends ends when the next
prompt comes back, or when the session leaves (interrupted, exited, stopped).
bridge_events says so, in structure: a journal the bridge keeps, and a sink
-- the MCP event service (bridge_subscriptions), or one a test injects:

    TurnTracker(session_id, sink=None, group=None)
    tracker.start_turn(now)          one submitted turn begins
    tracker.finish(outcome, now)     it reached its next prompt, or the
                                     session ended on it (or without it)
    tracker.events()                 the bounded journal

Each finished turn yields one event, named ``spear.turn.finished``: a stable
id the session and the turn's position within it fix, and a payload of
metadata only -- session, supervision group, turn, state, outcome,
timestamps, and the SPEAR task id when the audit names one. The console is never in the payload; it is
the operator's record, on disk, and the event points at the session. The
outcome names what the bridge observed -- the prompt came back, or the
session stopped -- and nothing more: a finished turn is not a validated one.
"""

from __future__ import annotations

import time

EVENT_TURN_FINISHED = "spear.turn.finished"

# A turn is observed to end one of these ways. Each names what the bridge saw
# (a prompt, a stop), not how the work went.

OUTCOME_IDLE = "idle"
OUTCOME_INTERRUPTED = "interrupted"
OUTCOME_EXITED = "exited"

# What the bridge observed of the session's turns, read through describe().
# A client verifying its own dispatch needs to know whether the turn it
# sent is the one the bridge saw end, and how it ended -- idle alone does
# not distinguish a calm finish from an interrupted one. The keys are the
# event payload's, minus what never leaves the tracker:

OUTCOME_FIELDS = ("turn", "outcome", "state", "id", "task_id")

# A finished turn keeps these, and nothing of the console, the question or
# the reasoning: a consumer of the journal may not learn more from it than
# from the bridge's tool answers.

OUTCOMES = (OUTCOME_IDLE, OUTCOME_INTERRUPTED, OUTCOME_EXITED)
PAYLOAD_FIELDS = ("id", "type", "session", "group", "turn", "state", "outcome",
                  "started_at", "finished_at", "duration_ms", "task_id")

# The journal is a recent ring, not a record: a long session keeps its last
# events, and the audit under SPEAR_STATE_DIR keeps the conversation.

JOURNAL_LIMIT = 512


def stamp(moment=None):
    """An RFC 3339 timestamp, seconds precision, the local zone named."""
    moment = time.time() if moment is None else moment

    return time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(moment)) \
        + time.strftime("%z", time.localtime(moment))[:3] + ":" \
        + time.strftime("%z", time.localtime(moment))[3:]


def make_event_id(session, turn):
    """The one id a session and a submitted-turn position give: stable, and
    different for a different turn of the same session, of another one."""

    return f"{EVENT_TURN_FINISHED}:{session}:{turn}"


class TurnTracker:
    """The submitted turns of one session, and what each of them ended in."""

    def __init__(self, session_id, sink=None, limit=JOURNAL_LIMIT, clock=stamp,
                 group=None):
        self.session = session_id
        self.group = group
        self.sink = sink
        self._limit = limit
        self._clock = clock
        self._turn = 0
        self._open = None
        self._events = []
        self._ids = set()

    def start_turn(self, moment=None):
        """A submitted turn of this session begins."""
        self._turn += 1
        self._open = {"turn": self._turn, "started": time.time(),
                      "started_at": self._clock(moment)}
        return self._turn

    def mark_interrupted(self):
        """The bridge interrupted the open turn: when it ends, the bridge
        said so. Nothing open (the interrupt met the prompt) marks nothing."""

        if self._open is not None:
            self._open["interrupted"] = True

    @property
    def marked_interrupted(self):
        """The open turn, if any, was interrupted: read before it is finished,
        for the state a finish then names."""

        return bool(self._open and self._open.get("interrupted"))

    def finish(self, outcome, moment=None, state=None, task_id=None):
        """The open turn reached its end, or the session ended on it.

        One event per turn actually opened, whatever else has been observed:
        an end already emitted for the turn, an end with no turn open, and a
        different end of the same turn all return the first one, or nothing.
        A prompt that came back after an interrupt was observed names the
        interrupt, not the calm: the end is 'interrupted', not 'idle'.
        """
        if self._open is None or outcome not in OUTCOMES:
            return None

        if self._open.pop("interrupted", False) and outcome == OUTCOME_IDLE:
            outcome = OUTCOME_INTERRUPTED

        event = {
            "id": make_event_id(self.session, self._open["turn"]),
            "type": EVENT_TURN_FINISHED,
            "session": self.session,
            **({"group": self.group} if self.group else {}),
            "turn": self._open["turn"],
            "state": state or outcome,
            "outcome": outcome,
            "started_at": self._open["started_at"],
            "finished_at": self._clock(moment),
            "duration_ms": max(0, int((time.time() - self._open["started"])
                                      * 1000)),
        }

        if task_id:
            event["task_id"] = task_id

        # The end of a turn is its: a later end of the same turn, or an end
        # with no turn open, changes nothing.

        self._open = None
        self._events.append(event)
        self._ids.add(event["id"])
        self._journal()

        if self.sink is not None:
            self._deliver(event)

        return event

    def events(self):
        """The finished turns of this session, oldest first, bounded."""

        return list(self._events)

    def describe(self):
        """What the bridge observed of the turns, for describe().

        The last finished turn's outcome (the most recent event, if any),
        and whether a turn is open and unobserved. Metadata only, as the
        events are: no console, no message. A client verifying its own
        dispatch reads the outcome of exactly the turn it sent; an older
        bridge that has no such record answers without it, and the caller
        must then treat the turn as unverifiable rather than assume an end.
        """

        out = {"turns_seen": self._turn}

        if self._events:
            last = self._events[-1]
            out["last_outcome"] = {key: last[key]
                                   for key in OUTCOME_FIELDS if key in last}

        if self._open is not None:
            out["open_turn"] = self._open["turn"]

        return out

    def known_ids(self):
        """The event ids emitted for this session: nothing leaves twice."""

        return set(self._ids)

    def _journal(self):
        if len(self._events) > self._limit:
            dropped = self._events[:len(self._events) - self._limit]
            self._events = self._events[-self._limit:]

            for event in dropped:
                self._ids.discard(event["id"])

    def _deliver(self, event):
        """The sink takes a copy of what the journal keeps.

        It is called on the thread that saw the turn end, under the session's
        lock, so it must not block: the event service only schedules the
        delivery, on its own bounded workers. A failure in it is not the
        session's: the turn is finished either way.
        """
        try:
            self.sink(dict(event))
        except Exception:
            pass
