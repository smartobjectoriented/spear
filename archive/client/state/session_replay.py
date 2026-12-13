"""Record what the model said once, and hand it back for free ever after.

Most of what breaks in a long turn is not the model. It is the harness around
it: when the nudge fires, whether a refused round counts, whether a redirect
reaches the model, whether a guard leaves anything standing. All of that is
deterministic, and all of it was diagnosed one afternoon by watching a
ten-minute live run twelve times over -- two and three quarter hours to learn
nine facts that a fixed transcript would have given in seconds.

So the model's side of a session is recorded once and replayed afterwards. The
harness runs for real: real tools, real files, real gates, real guards. Only
the provider is a recording, which is the one part a harness change is not
supposed to alter.

    SPEAR_RECORD_TURNS=/path/run.jsonl   spear-chat ...   # once, live
    SPEAR_REPLAY_TURNS=/path/run.jsonl   spear-chat ...   # as often as needed

What this is honest about: replay answers "what does the harness do with this
transcript", not "what would the model do now". A change that alters what the
model is ASKED still needs a live run to judge -- the replay will faithfully
give back the old answers to the new questions. It is a fast filter in front
of the slow test, never a replacement for it.

When the harness inserts rounds the recording does not have -- which is
exactly what a new redirect does -- the recording runs out. That is reported
as an ordinary end of turn carrying a marker, not as an error: a redirect that
the model never answers is itself the thing under test.
"""

from __future__ import annotations

import hashlib
import hmac
import json
import os
import threading

from models.model_backend import ModelToolCall, ModelTurn, RawTurn, StopReason

RECORD_ENV = "SPEAR_RECORD_TURNS"
REPLAY_ENV = "SPEAR_REPLAY_TURNS"

#: Environment variable the operator uses to restate the conditions of an
#: older coding recording whose header predates them. Same field names as
#: the header: one vocabulary, no implied value.
REPLAY_CONDITIONS_ENV = "SPEAR_REPLAY_CONDITIONS"

#: The header fields that make a coding recording replayable. A recording
#: with none of them is either a non-coding legacy session -- which never
#: ran the core and opens as before -- or a coding session recorded before
#: conditions existed, which is refused until they are restated.
CONTEXT_WINDOW_FIELD = "context_window"
RESPONSE_CAP_FIELD = "response_cap"
THINKING_PROFILE_FIELD = "thinking_profile"
THINKING_BUDGET_FIELD = "thinking_budget"

_CONDITION_FIELDS = (CONTEXT_WINDOW_FIELD, RESPONSE_CAP_FIELD,
                     THINKING_PROFILE_FIELD, THINKING_BUDGET_FIELD)


class ReplayConditionsError(ValueError):
    """The recording's conditions are missing, invalid, or incomplete.

    Refuses the replay rather than falling back: a replay under a guessed
    window answers a different question than the one that was recorded.
    """


#: The environment variable the operator uses to hand the process the
#: verification key that makes a content check possible. The key lives in
#: the process only: each instance reads it once at open, and it is never
#: written into a recording, a trace, or a report.
RESULT_KEY_ENV = "SPEAR_REPLAY_RESULT_KEY"

#: The content reference a recorded expectation carries when the operator
#: wants its results compared by content. A recording never keeps result
#: text or arguments, so this is one bounded fingerprint of the content.
CONTENT_FIELD = "content_ref"

#: How many characters of a content fingerprint one expectation holds, and
#: how many of one divergence's detail a report keeps. Bounded so the
#: evidence stays evidence.
CONTENT_CHARS = 64
DIVERGENCE_DETAIL_CHARS = 240


def _load_result_key(raw=None):
    """The operator's verification key for this process, or None.

    Called without an argument the key is read from `RESULT_KEY_ENV`; called
    with one the argument is used and the environment is not consulted, so a
    test may supply a key without touching the process environment. An empty
    or whitespace key counts as no key at all, and a caller that never
    loaded one falls back to the environment.
    """
    if raw is None:
        raw = os.environ.get(RESULT_KEY_ENV, "")

    return str(raw or "").strip() or None


def result_content(text, key) -> str | None:
    """One bounded fingerprint of a result, or None without a key.

    A fingerprint is a keyed digest (HMAC-SHA-256) so it cannot confirm a
    guess about the content offline; without a key there is no reference --
    an unkeyed SHA-256 of a result is an offline-verifiable claim about it,
    which the recording must never carry. Either way the fingerprint is
    bounded, is not the content, and never the key.
    """
    if not key:
        return None

    raw = (text or "").encode("utf-8", "replace")
    digest = hmac.new(key.encode("utf-8"), raw, hashlib.sha256).hexdigest()

    return digest[:CONTENT_CHARS]


def record_tool_result_line(path, item, *, key=None, lock=None):
    """Append one tool result as an expectation a replay can check against.

    The recording holds what the model said; this holds what its calls
    produced, so a replay can say whether a result diverged. No result text
    and no argument ever enters the line: what is kept is the position's own
    identity (the call id when there is one, the tool name otherwise) and
    the structured verdict. The content is comparable only through one
    bounded keyed reference, and only when the operator supplied a key --
    without one the line carries no reference at all, and the replay will
    say so rather than agree with itself. See `result_content` and
    `CONTENT_FIELD`.
    """
    line = {
        "kind": "tool_result",
        "call_id": str(getattr(item, "call_id", "") or ""),
        "name": str(getattr(item, "name", "") or ""),
        "ok": bool(getattr(item, "ok", False)),
        "refused": bool(getattr(item, "refused", False)),
        "exit_code": getattr(item, "exit_code", None),
    }

    reference = result_content(getattr(item, "result", "") or "", key)

    if reference:
        line[CONTENT_FIELD] = reference

    write = lambda: _append_jsonl(path, line)

    if lock is not None:
        with lock:
            write()
    else:
        write()


def _append_jsonl(path: str, line: dict):
    with open(path, "a", encoding="utf-8") as handle:
        handle.write(json.dumps(line, ensure_ascii=False) + "\n")


class ResultComparison:
    """One replay's tool results, checked against its recording.

    Two passes, because they answer different questions. Structure --
    position, call id, tool name, and the structured verdict (ok, refused,
    exit code) -- answers from the recording alone. Content -- whether the
    result text is the recorded one -- answers only when the operator
    supplied a verification key and the recording carries a content
    reference; without them the answer is not agreement but an explicit
    unavailability, and the absence of proof is never counted as a match.

    Divergences are collected, never raised: the replay goes on, and the
    first point is the one that carries the evidence.
    """

    def __init__(self, expected_results=(), *, key=None):
        self.expected = [dict(row) for row in expected_results or ()]
        self.key = key
        self.divergences = []
        self.notices = []
        self.checked = 0
        self.content_compared = 0

    @property
    def content_checkable(self) -> bool:
        """Whether the content pass could run: a key, and a reference."""
        return (self.key is not None
                and any(row.get(CONTENT_FIELD) for row in self.expected))

    def _evidence(self, category, position, expected, item, detail):
        """What a reader is told about one call: where it was, which it
        was, and what kind of fact diverged. Never a result, never an
        argument, never a fingerprint."""
        observed = {"ok": bool(getattr(item, "ok", False)),
                    "refused": bool(getattr(item, "refused", False)),
                    "exit_code": getattr(item, "exit_code", None)}
        evidence = {
            "category": category,
            "position": position,
            "call_id": str(getattr(item, "call_id", "") or "")
            or str((expected or {}).get("call_id") or ""),
            "name": str(getattr(item, "name", "") or "")
            or str((expected or {}).get("name") or ""),
            "detail": detail[:DIVERGENCE_DETAIL_CHARS],
        }

        if category == "verdict" and expected is not None:
            evidence["expected"] = {field: expected.get(field)
                                    for field in observed}
            evidence["observed"] = observed

        return evidence

    def _diverge(self, category, position, expected, item, detail):
        evidence = self._evidence(category, position, expected, item, detail)
        self.divergences.append(evidence)

        return evidence

    def _unavailable(self, category, position, expected, item, detail):
        """The unavailability evidence, once per category: it is not a
        match, and reporting it twice would look like two findings."""
        if any(notice["category"] == category for notice in self.notices):
            return None

        evidence = self._evidence(category, position, expected, item, detail)
        self.notices.append(evidence)

        return evidence

    def check(self, item) -> dict | None:
        """Compare one arrived result against the expectation at its
        position, and return the first structured evidence produced --
        a divergence or an unavailability -- or None."""
        position = self.checked
        self.checked += 1
        expected = (self.expected[position]
                    if position < len(self.expected) else None)

        if expected is None:
            return self._unavailable(
                "no_expectation", position, None, item,
                "the recording holds no result expectation at this "
                "position, so this call was compared against nothing; the "
                "absence of proof is evidence of nothing checked, not of "
                "agreement")

        recorded_id = str(expected.get("call_id") or "")
        observed_id = str(getattr(item, "call_id", "") or "")

        if recorded_id and recorded_id != observed_id:
            return self._diverge(
                "identity", position, expected, item,
                f"call id {recorded_id!r} was recorded, {observed_id!r} "
                f"arrived")

        recorded_name = str(expected.get("name") or "")

        if recorded_name != str(getattr(item, "name", "") or ""):
            return self._diverge(
                "identity", position, expected, item,
                f"tool {recorded_name!r} was recorded, "
                f"{str(getattr(item, 'name', '') or '')!r} arrived")

        observed = {"ok": bool(getattr(item, "ok", False)),
                    "refused": bool(getattr(item, "refused", False)),
                    "exit_code": getattr(item, "exit_code", None)}

        for field, value in observed.items():
            if expected.get(field) != value:
                return self._diverge(
                    "verdict", position, expected, item,
                    f"{field} differs: recorded {expected.get(field)!r}, "
                    f"observed {value!r}")

        # The structure agrees. Content is the second question, and it
        # has an answer only with a key and a reference.
        reference = str(expected.get(CONTENT_FIELD) or "")

        if not reference:
            return self._unavailable(
                "content_unavailable", position, expected, item,
                "the recording states no content reference, so the result "
                "content was not evaluated; the structural facts agree and "
                "that is all that is claimed")

        if self.key is None:
            return self._unavailable(
                "content_unavailable", position, expected, item,
                f"no verification key is available ({RESULT_KEY_ENV} names "
                f"it), so the result content was not evaluated; the "
                f"structural facts agree and that is all that is claimed")

        observed_ref = result_content(
            getattr(item, "result", "") or "", self.key) or ""

        if not hmac.compare_digest(observed_ref, reference):
            return self._diverge(
                "content", position, expected, item,
                "the result content differs from the recorded reference")

        self.content_compared += 1

        return None

    def report(self) -> dict:
        """What the comparison has to say once the replay is over.

        `agreement` is True only when every expectation the recording holds
        was met, compared with content where content could be compared, and
        nothing diverged or remained unavailable along the way. A partially
        checked series, a missing reference and an unrun content pass are
        all not agreement, and the report says which it is.
        """
        return {
            "checked": self.checked,
            "expected": len(self.expected),
            "divergences": list(self.divergences),
            "first_divergence": self.divergences[0] if self.divergences else None,
            "content_checked": self.content_compared,
            "content_unavailable": self.notices[0] if self.notices else None,
            "agreement": (bool(self.expected)
                          and self.checked == len(self.expected)
                          and not self.divergences
                          and not self.notices
                          and self.content_compared == len(self.expected)),
        }


def _token_count(value):
    """A token count as a positive int, and nothing else counts.

    bools are refused even though they are ints in Python -- True is not a
    window -- and a value int() would quietly truncate (2048.7) is invalid
    too: a recording that says 2048.7 said it wrong.
    """
    if isinstance(value, bool):
        return None

    if isinstance(value, int):
        return value if value > 0 else None

    if isinstance(value, float) and value.is_integer() and value > 0:
        return int(value)

    return None


def _header_conditions(header):
    """The validated condition fields of a header line, or {} when it has none.

    A header that states none of the fields is a pre-condition recording and
    gets {}; a header that states some and not all is broken, and says so.
    """
    stated = {field: header[field] for field in _CONDITION_FIELDS
              if field in header}

    if not stated:
        return {}

    missing = [field for field in _CONDITION_FIELDS if field not in stated]

    if missing:
        raise ReplayConditionsError(
            f"the recording's conditions are incomplete: missing "
            f"{', '.join(missing)}; restate them with {REPLAY_CONDITIONS_ENV}")

    window = _token_count(stated[CONTEXT_WINDOW_FIELD])

    if window is None:
        raise ReplayConditionsError(
            f"{CONTEXT_WINDOW_FIELD}={stated[CONTEXT_WINDOW_FIELD]!r}: the "
            f"context window must be a positive number of tokens")

    cap = _token_count(stated[RESPONSE_CAP_FIELD])

    if cap is None:
        raise ReplayConditionsError(
            f"{RESPONSE_CAP_FIELD}={stated[RESPONSE_CAP_FIELD]!r}: the "
            f"per-response cap must be a positive number of tokens")

    from models.thinking import PROFILES

    profile = stated[THINKING_PROFILE_FIELD]

    if not isinstance(profile, str) or profile.strip().lower() not in PROFILES:
        raise ReplayConditionsError(
            f"{THINKING_PROFILE_FIELD}={profile!r}: expected one of "
            f"{', '.join(PROFILES)}")

    profile = profile.strip().lower()
    budget = stated[THINKING_BUDGET_FIELD]

    if profile == "bounded":
        value = _token_count(budget)

        if value is None:
            raise ReplayConditionsError(
                f"{THINKING_BUDGET_FIELD}={budget!r}: the bounded profile "
                f"needs a positive number of reasoning tokens")

        budget = value
    else:
        # A budget on any other profile is invalid, exactly as the live
        # ThinkingPolicy refuses it: the header and the command line carry
        # the same contract, so neither may imply a value the other rejects.
        if budget is not None:
            raise ReplayConditionsError(
                f"{THINKING_BUDGET_FIELD} is set but {THINKING_PROFILE_FIELD} "
                f"is {profile!r}: a budget applies only to the bounded profile")

        budget = None

    return {CONTEXT_WINDOW_FIELD: window, RESPONSE_CAP_FIELD: cap,
            THINKING_PROFILE_FIELD: profile, THINKING_BUDGET_FIELD: budget}


def _recorded_conditions(inner, window=None) -> dict:
    """The effective conditions of a live backend, as the header states them.

    All four fields or none: a header that knows the window but not the cap
    would be a condition set no replay could validate, so it states nothing
    and the recording replays as what it honestly is -- a pre-condition one.

    Read off the backend and the process the session started in: the header
    must carry the values the session ran under, not the defaults it would
    have liked to. `window` is the settled context window when the caller
    knows it; without it the backend and the environment are asked.
    """
    from agent.integration import agent_core_turn

    cap = _token_count(getattr(inner, "response_cap", None))

    if cap is None:
        cap = _token_count(agent_core_turn.RESPONSE_MAX_TOKENS)

    if window is None:
        window = _token_count(getattr(inner, "context_window", None))

    if window is None:
        window = _token_count(os.environ.get("SPEAR_CTX", ""))

    if window is None or cap is None:
        # All four or none: an incomplete header would be a condition set
        # no replay could validate, so the recording states nothing and
        # replays as what it honestly is -- a pre-condition one. note_context_window
        # restates the full set once the window is resolved.
        return {}

    fields = {CONTEXT_WINDOW_FIELD: window, RESPONSE_CAP_FIELD: cap}
    policy = getattr(inner, "thinking", None)

    if policy is None:
        from models.thinking import ThinkingPolicy

        try:
            policy = ThinkingPolicy.from_env(os.environ)
        except Exception:
            # A backend whose thinking cannot be read records no conditions;
            # the live session still runs, and only replay refuses.
            policy = None

    if policy is None:
        return {}

    fields[THINKING_PROFILE_FIELD] = policy.profile
    fields[THINKING_BUDGET_FIELD] = policy.budget

    return fields


def conditions_from_env(environ=None):
    """Conditions restated at the command line, validated, or None.

    This is the only way an older coding recording may run: its header
    predates conditions, and the operator states them explicitly instead.
    Partial or invalid values are refused -- there is no implied value.
    """
    environ = os.environ if environ is None else environ
    raw = (environ.get(REPLAY_CONDITIONS_ENV) or "").strip()

    if not raw:
        return None

    try:
        stated = json.loads(raw)
    except ValueError:
        raise ReplayConditionsError(
            f"{REPLAY_CONDITIONS_ENV} must be a JSON object stating "
            f"{', '.join(_CONDITION_FIELDS)}") from None

    if not isinstance(stated, dict):
        raise ReplayConditionsError(f"{REPLAY_CONDITIONS_ENV} must be a JSON object")

    unknown = sorted(set(stated) - set(_CONDITION_FIELDS))

    if unknown:
        raise ReplayConditionsError(
            f"{REPLAY_CONDITIONS_ENV} states unknown field(s) "
            f"{', '.join(repr(name) for name in unknown)}")

    missing = [field for field in _CONDITION_FIELDS
               if stated.get(field) is None and field != THINKING_BUDGET_FIELD]

    if missing:
        raise ReplayConditionsError(
            f"{REPLAY_CONDITIONS_ENV} is missing "
            f"{', '.join(missing)}; no value is implied")

    return _header_conditions(stated)

# What a replayed turn says once the recording is spent. Deliberately plain
# text with no tool call: the harness must end the turn, not loop on it.
EXHAUSTED_TEXT = ("[replay] the recording ends here; this turn asked for more "
                  "rounds than the recorded session had")


def _turn_to_dict(turn) -> dict:
    return {
        "text": turn.text,
        "tool_calls": [{"id": call.id, "name": call.name,
                        "arguments": dict(call.arguments)}
                       for call in turn.tool_calls],
        "stop_reason": str(getattr(turn.stop_reason, "value", turn.stop_reason)),
        "usage": dict(turn.usage) if turn.usage else None,
        "error": turn.error,
    }


def _turn_from_dict(raw) -> ModelTurn:
    calls = tuple(
        ModelToolCall(item["id"], item["name"], dict(item.get("arguments") or {}))
        for item in raw.get("tool_calls") or ()
    )

    try:
        stop = StopReason(raw.get("stop_reason") or "end_turn")
    except ValueError:
        stop = StopReason.OTHER

    return ModelTurn(raw.get("text") or "", calls, stop,
                     usage=raw.get("usage"), error=raw.get("error"))


def _raw_turn_from_dict(raw) -> RawTurn:
    # Calls come back as recorded: arguments stay the original JSON text and
    # are not parsed here, so replay gives back what the wire said.
    calls = tuple(dict(item) for item in raw.get("calls") or ())

    return RawTurn(raw.get("text") or "", calls,
                   raw.get("finish_reason"),
                   reasoning=raw.get("reasoning") or "",
                   usage=raw.get("usage"), error=raw.get("error"),
                   metrics=raw.get("metrics"))


class RecordingBackend:
    """A real backend that also writes down every turn it produces.

    Appended per turn rather than written at the end: a session that is
    interrupted -- and the long ones are -- still leaves everything it got
    up to that point, which is usually the part worth replaying.
    """

    def __init__(self, inner, path):
        self.inner = inner
        self.path = path
        self._lock = threading.Lock()
        self.expected = []
        self.divergences = []
        self._result_index = 0

        # The operator's key, read once for this instance: the expectations
        # it fingerprints are comparable by content only when one is here,
        # and the key itself never reaches the file.
        self.result_key = _load_result_key()

        directory = os.path.dirname(os.path.abspath(path))

        if directory:
            os.makedirs(directory, exist_ok=True)

        with open(path, "w", encoding="utf-8") as handle:
            # Written now, not on the first turn: the conditions are read off
            # the inner backend and the process environment, both of which
            # exist by the time a recording is opened, and the header is the
            # one line a reader must have even for a session that records no
            # turn at all.
            handle.write(json.dumps({
                "kind": "header",
                "model": getattr(inner, "model", ""),
                **_recorded_conditions(inner),
            }) + "\n")

    def discover_model_name(self):
        return self.inner.discover_model_name()

    def complete_messages(self, messages, tools, **kwargs):
        turn = self.inner.complete_messages(messages, tools, **kwargs)

        with self._lock:
            with open(self.path, "a", encoding="utf-8") as handle:
                handle.write(json.dumps({
                    "kind": "raw_turn", "text": turn.text,
                    "calls": list(turn.calls), "finish_reason": turn.finish_reason,
                    "usage": dict(turn.usage) if turn.usage else None,
                    "metrics": dict(turn.metrics) if getattr(turn, "metrics", None) else None,
                }, ensure_ascii=False) + "\n")

        return turn

    def record_tool_result(self, item):
        """Keep what one core call produced, beside the turn that asked it.

        The expectation a replay checks its own results against: the
        call's identity, its structured verdict, and -- when the operator
        supplied a key -- one bounded keyed reference to its content. No
        result text and no argument is kept, so the recording stays evidence
        rather than a second copy of the run. Appended as the session runs,
        like the turns; an unwritable file must not cost the session.
        """
        try:
            record_tool_result_line(self.path, item, key=self.result_key,
                                    lock=self._lock)
        except OSError:
            pass

    # The runtime reads the reply budget off whatever backend it holds;
    # recording must not hide it.

    @property
    def max_tokens(self):
        return getattr(self.inner, "max_tokens", None)

    @property
    def streams_cancellably(self):
        return getattr(self.inner, "streams_cancellably", False)

    @property
    def thinking_label(self):
        return getattr(self.inner, "thinking_label", None)

    def complete(self, **kwargs):
        turn = self.inner.complete(**kwargs)

        with self._lock:
            try:
                with open(self.path, "a", encoding="utf-8") as handle:
                    handle.write(json.dumps(_turn_to_dict(turn),
                                            ensure_ascii=False) + "\n")
            except OSError:
                # A recording that cannot be written must not cost the user
                # the session it was recording.
                pass

        return turn

    def note_context_window(self, window):
        """The window this process settled on after the backend was built.

        The backend exists before the window is resolved, and the resolved
        window is the one the session plans against, so the header has to be
        completed once it is known -- with the full condition set, all four
        fields or none, computed from the resolved window.

        This runs at startup, before the first call: while the file holds
        nothing but the header, the header is completed in place with the
        full set. Once turns are recorded the file is append-only evidence
        and the existing header is kept as it is -- a late helper call must
        never truncate or rewrite the turns already written.
        """
        window = _token_count(window)

        if window is None:
            return

        fields = _recorded_conditions(self.inner, window)

        if not fields:
            return

        with self._lock:
            try:
                with open(self.path, "r", encoding="utf-8") as handle:
                    lines = handle.read().splitlines(keepends=True)
            except OSError:
                return

            if not lines or len(lines) > 1:
                # An empty file has no header to complete; a file that
                # already holds turns keeps its header untouched.
                return

            try:
                header = json.loads(lines[0])
            except ValueError:
                return

            if not isinstance(header, dict) or header.get("kind") != "header":
                return

            if all(header.get(field) == value
                   for field, value in fields.items()):
                return

            header.update(fields)

            with open(self.path, "w", encoding="utf-8") as handle:
                handle.write(json.dumps(header, ensure_ascii=False) + "\n")


class ReplayBackend:
    """The recorded turns, in order, at no cost.

    `use_tools` from the harness is not consulted: the recording holds what
    the model actually did, and a replayed tool call arriving in a round
    where the harness has closed the tool window is a real finding about the
    harness, not a fault of the replay.
    """

    def __init__(self, path, conditions=None):
        self.path = path
        self.model = ""
        self.conditions = {}
        self.turns = []
        self.index = 0
        self.calls = []

        # Raw turns (complete_messages) keep their own sequence and cursor:
        # side calls interleaved into a session must not consume core entries,
        # and core turns must not consume side entries.
        self.raw_turns = []
        self.raw_index = 0
        self.expected_results = []

        # The operator's key, read once for this instance: the expectations
        # this replay checks against carry keyed references only when the
        # recording was made under one, and without a key here the content
        # pass says it could not run rather than agreeing with itself. The
        # key itself never reaches a recording, a trace or a report.
        self.result_key = _load_result_key()

        # The results a replay produced, checked against the expectations
        # the recording holds. A recording that holds none says so rather
        # than agreeing with itself.
        self.comparison = ResultComparison(key=self.result_key)
        self._lock = threading.Lock()
        header = {}

        with open(path, "r", encoding="utf-8") as handle:
            for line in handle:
                if not line.strip():
                    continue

                raw = json.loads(line)

                if raw.get("kind") == "header":
                    self.model = raw.get("model") or ""
                    header = raw
                    continue

                if raw.get("kind") == "tool_result":
                    self.expected_results.append(dict(raw))
                    continue

                if raw.get("kind") == "raw_turn":
                    self.raw_turns.append(_raw_turn_from_dict(raw))
                    continue

                # The bridge records each turn's terminal reason beside the
                # turns (client/cli/rag_chat.py). It is a marker for a
                # reader of the recording, not a turn: skipped here it
                # leaves the replayed sequence exactly what the model said,
                # and no other kind is touched.
                if raw.get("kind") == "turn_end":
                    continue

                self.turns.append(_turn_from_dict(raw))

        # Validated at open, before any provider is touched. The conditions
        # are the session's own: the replay must run under the window, the
        # reply cap and the thinking profile the recording was made with.
        self.conditions = _header_conditions(header)
        self.comparison = ResultComparison(self.expected_results,
                                           key=self.result_key)

        if conditions:
            unknown = sorted(set(conditions) - set(_CONDITION_FIELDS))

            if unknown:
                raise ReplayConditionsError(
                    f"restated conditions state unknown field(s) "
                    f"{', '.join(repr(name) for name in unknown)}")

            restated = _header_conditions(conditions)

            if not self.conditions:
                # The explicit mechanism exists for an older coding record
                # that states no conditions: this is where it fills them in.
                self.conditions = restated or self.conditions
            elif restated:
                # A recording that already states validated conditions keeps
                # them: a restatement may repeat them, never replace them.
                conflicting = sorted(field for field, value in restated.items()
                                     if self.conditions.get(field) != value)

                if conflicting:
                    raise ReplayConditionsError(
                        f"restated conditions contradict the recording's "
                        f"own: {', '.join(conflicting)} differ; the "
                        f"recording's conditions stand")

    @property
    def context_window(self):
        return self.conditions.get(CONTEXT_WINDOW_FIELD)

    @property
    def response_cap(self):
        return self.conditions.get(RESPONSE_CAP_FIELD)

    @property
    def thinking(self):
        """The recording's thinking as the runtime's ThinkingPolicy contract.

        The validated profile and budget come back as the same frozen policy
        the live backends carry, so the banner and any caller that reads the
        policy read it off the replay too. None when the recording states no
        conditions.
        """
        profile = self.conditions.get(THINKING_PROFILE_FIELD)

        if profile is None:
            return None

        from models.thinking import ThinkingPolicy

        return ThinkingPolicy(profile,
                              self.conditions.get(THINKING_BUDGET_FIELD))

    @property
    def thinking_label(self):
        policy = self.thinking

        return policy.describe() if policy is not None else None

    def apply_runtime_conditions(self):
        """Set the runtime's planning window from the recording, and say
        whether the backend's per-call cap depends on the core.

        The replay runs under the recorded conditions before anything is
        asked of any provider: model_io.CTX_LIMIT drives the planning
        window and the token budgets. The per-call cap is NOT applied
        here: agent_core_turn reads it off this backend's validated
        response_cap at instance level, so the global RESPONSE_MAX_TOKENS
        (from the environment or the CLI) is left alone -- one replay must
        not change what the process-wide default is for anything else.
        """
        if not self.conditions:
            return False

        from cli import model_io

        model_io.CTX_LIMIT = self.conditions[CONTEXT_WINDOW_FIELD]
        model_io.CTX_SOURCE = f"replay {os.path.basename(self.path)}"

        os.environ["SPEAR_CTX"] = str(self.conditions[CONTEXT_WINDOW_FIELD])

        return True

    def discover_model_name(self):
        return self.model or "replay"

    @property
    def divergences(self):
        """The result divergences seen so far, first one first.

        Kept on the comparison, not here: one replay has one sequence of
        results and one answer about it.
        """
        return self.comparison.divergences

    @property
    def result_report(self):
        """What the result comparison has to say, once the replay is over."""
        return self.comparison.report()

    @property
    def exhausted(self):
        return self.index >= len(self.turns)

    @property
    def raw_exhausted(self):
        return self.raw_index >= len(self.raw_turns)

    def complete(self, *, system="", conversation=(), tools=(), use_tools=True,
                 on_token=None):
        self.calls.append({"use_tools": use_tools,
                           "messages": len(list(conversation))})

        if self.exhausted:
            return ModelTurn(EXHAUSTED_TEXT, (), StopReason.END_TURN)

        turn = self.turns[self.index]
        self.index += 1

        # The spinner is fed so a replayed run looks like a run; it costs
        # nothing and keeps the CLI's own code on one path.
        if on_token and turn.text:
            on_token()

        return turn

    def complete_messages(self, messages, tools, *, max_tokens, on_token=None,
                          stop=None):
        if self.raw_exhausted:
            return RawTurn(EXHAUSTED_TEXT, (), "end_turn")

        turn = self.raw_turns[self.raw_index]
        self.raw_index += 1

        # Fed the same way complete() feeds it: the spinner only.
        if on_token and turn.text:
            on_token()

        return turn


def refuse_without_conditions(backend):
    """A coding replay whose recording states no conditions is refused.

    The error names the fix: restating the conditions with
    REPLAY_CONDITIONS_ENV, or replaying the recording as a non-coding
    session. There is no implied fallback window.
    """
    raise ReplayConditionsError(
        f"{backend.path} states no conditions, so a coding session cannot "
        f"replay it: its context window, per-response cap and thinking "
        f"profile are not known. Re-state them with "
        f"{REPLAY_CONDITIONS_ENV}, or replay it as a non-coding session")


def wrap(backend, coding=False):
    """The backend this process should actually use, per the environment.

    Replay wins over record: asked for both, the intent is to replay, and
    recording a replay would overwrite the recording with itself.

    `coding` marks a session that ran the agent core: a coding replay whose
    recording states no conditions is refused here, at startup and before
    any provider is touched. Left open, the recording is classified by what
    it holds -- turns of raw core calls (complete_messages) are a coding
    session, so they are held to the same rule; anything else is an ordinary
    session that may be older than conditions and opens as before.

    The conditions may be restated explicitly (REPLAY_CONDITIONS_ENV), which
    never rewrites the source JSONL.
    """
    replay = os.environ.get(REPLAY_ENV, "").strip()

    if replay:
        conditions = conditions_from_env()
        backend = ReplayBackend(replay, conditions=conditions)

        if coding and not backend.conditions:
            refuse_without_conditions(backend)

        return backend

    record = os.environ.get(RECORD_ENV, "").strip()

    if record:
        return RecordingBackend(backend, record)

    return backend
