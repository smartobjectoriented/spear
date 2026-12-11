"""MCP Events for the ChatGPT bridge: spear.turn.finished, over webhooks.

The bridge offers one event type, the end of a turn of a supervised SPEAR
session, through the Events extension (io.modelcontextprotocol/events) in the
form ChatGPT subscribes to it: events/list, events/subscribe (create and
refresh), events/unsubscribe, webhook delivery only.

    service = EventService(groups=..., path=..., principal=...)
    service.handle(method, params, principal)   one events/* request
    service.publish(tracker_event)              a turn ended (never blocks)

Who may subscribe to what is the operator's: a session is supervised when it
is started in a supervision group the operator authorized, and a subscription
names one such group (and, optionally, one session of it). The subscriber is
the principal of the bridge's token; a subscription made under another token
is not delivered, and is terminated when the bridge starts.

A subscription is kept, secret included, in a file only the bridge's user can
read, so a granted lifetime survives a restart; a finite one always: no
subscription is granted without expiry. Nothing is delivered to a callback URL
before it echoed a signed challenge (verification is remembered per principal
and URL). The event says that a turn ended and how (idle, interrupted,
exited), with its session, group, turn number and times: never the message,
the console, the code or the model's reasoning. The supervisor reads those
through the bridge's tools.
"""

from __future__ import annotations

import collections
import hashlib
import hmac
import json
import os
import re
import secrets
import sys
import threading
import time
from pathlib import Path

from bridge import bridge_events, bridge_webhooks

EXTENSION = "io.modelcontextprotocol/events"
EVENT_NAME = bridge_events.EVENT_TURN_FINISHED
METHODS = ("events/list", "events/subscribe", "events/unsubscribe",
           "events/poll", "events/stream")
NAMED_METHODS = ("events/subscribe", "events/unsubscribe", "events/poll",
                 "events/stream")

# The extension's error codes. CallbackEndpointError is -32027 in the Beta
# specification; OpenAI's page names -32015, from an earlier draft.

INVALID_PARAMS = -32602
NOT_FOUND = -32023
FORBIDDEN = -32024
RESOURCE_EXHAUSTED = -32025
UNSUPPORTED = -32026
CALLBACK_ENDPOINT_ERROR = -32027

DEFAULT_TTL = 3600.0
MIN_TTL = 60.0
MAX_TTL = 86400.0
VERIFIED_FOR = 86400.0
ROTATION_GRACE = 300.0
MAX_SUBSCRIPTIONS = 64
VERIFICATIONS_PER_MINUTE = 6
DEDUPE_LIMIT = 4096

GROUP = re.compile(r"^[A-Za-z0-9_.-]{1,64}$")
SESSION = re.compile(r"^[A-Za-z0-9_.-]{1,128}$")

PAYLOAD_SCHEMA = {
    "type": "object",
    "properties": {
        "session": {"type": "string", "description": "The bridge session id."},
        "group": {"type": "string", "description": "Its supervision group."},
        "turn": {"type": "integer", "minimum": 1,
                 "description": "The submitted turn's position in the session."},
        "outcome": {"type": "string", "enum": list(bridge_events.OUTCOMES),
                    "description": "What the bridge observed: the prompt came "
                                   "back (idle), the turn was interrupted, or "
                                   "the session exited. Not a verdict on the work."},
        "state": {"type": "string"},
        "started_at": {"type": "string", "format": "date-time"},
        "finished_at": {"type": "string", "format": "date-time"},
        "duration_ms": {"type": "integer", "minimum": 0},
        "task_id": {"type": "string"},
    },
    "required": ["session", "group", "turn", "outcome", "state",
                 "started_at", "finished_at", "duration_ms"],
    "additionalProperties": False,
}
DATA_FIELDS = tuple(PAYLOAD_SCHEMA["properties"])


class EventError(Exception):
    def __init__(self, code, message, data=None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.data = data


def principal_for(token):
    """The subject of the bridge's token: stable for a token, and nothing of
    it that would let the token be recovered."""

    return "bridge-token:" + hashlib.sha256(token.encode()).hexdigest()[:16]


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"),
                      ensure_ascii=False)


def subscription_id(principal, url, name, arguments):
    key = canonical([principal, url, name, arguments])

    return "sub_" + hashlib.sha256(key.encode()).hexdigest()[:24]


def event_id(tracker_event):
    """The eventId, and the webhook-id ChatGPT wants equal to it: stable for
    a turn, in the webhook-id alphabet."""

    return "evt_" + hashlib.sha256(tracker_event["id"].encode()).hexdigest()[:32]


def iso(moment):
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(moment))


def occurrence(tracker_event):
    """The EventOccurrence of a tracker event: its metadata, nothing else."""

    data = {key: tracker_event[key] for key in DATA_FIELDS if key in tracker_event}

    return {"eventId": event_id(tracker_event), "name": EVENT_NAME,
            "timestamp": tracker_event["finished_at"], "data": data,
            "cursor": None}


def encode(body):
    raw = json.dumps(body, ensure_ascii=False, separators=(",", ":"),
                     allow_nan=False).encode("utf-8")

    if len(raw) > bridge_webhooks.MAX_BODY:
        raise ValueError("event body over 256 KiB")

    return raw


def catalog(groups):
    return [{
        "name": EVENT_NAME,
        "description": (
            "A submitted turn of a supervised SPEAR session ended: its prompt "
            "came back, it was interrupted, or the session exited. Carries "
            "the session, group, turn number, outcome and times, never the "
            "console or the conversation: read those with read_output, "
            "transcript and tool_results. A finished turn is not a validated one."),
        "delivery": ["webhook"],
        "inputSchema": {
            "type": "object",
            "properties": {
                "group": {"type": "string", "enum": sorted(groups),
                          "description": "The supervision group: sessions "
                                         "started with this group."},
                "session": {"type": "string", "pattern": SESSION.pattern,
                            "description": "Only this session of the group."},
            },
            "required": ["group"],
            "additionalProperties": False,
        },
        "payloadSchema": PAYLOAD_SCHEMA,
    }]


def _log(text):
    sys.stderr.write(f"[spear-bridge] events {text}\n")
    sys.stderr.flush()


class _Delivery:
    """One body for one subscription, retried on its own.

    An event looks its subscription up at every attempt: an expired,
    unsubscribed or revoked one is not delivered to. A control envelope
    (terminated) carries the destination it was made for.
    """

    def __init__(self, sub_id, message_id, body, label, fixed=None):
        self.sub_id = sub_id
        self.message_id = message_id
        self.body = body
        self.label = label
        self.fixed = fixed
        self.attempts = 0


class EventService:
    def __init__(self, *, groups, path, principal, transport=None,
                 dispatcher=None, clock=time.time,
                 backoff=bridge_webhooks.BACKOFF, callback_hosts=()):
        self.groups = frozenset(groups)
        self.path = Path(path)
        self.principal = principal
        self.callback_hosts = tuple(callback_hosts)
        self.transport = transport or bridge_webhooks.Transport(hosts=callback_hosts)
        self.dispatcher = dispatcher or bridge_webhooks.Dispatcher()
        self.clock = clock
        self.backoff = tuple(backoff)
        self.lock = threading.Lock()
        self.subscriptions = {}
        self.verified = {}
        self._session_group = lambda session: None
        self._sent = collections.OrderedDict()
        self._verifications = collections.defaultdict(collections.deque)
        self.delivered = 0
        self.abandoned = 0
        self._load()

    # ── state ────────────────────────────────────────────────────────

    def attach(self, session_group):
        """How the service learns a live session's group: a callable from
        session id to group, or None for a session it does not know."""

        self._session_group = session_group

    def _load(self):
        try:
            stored = json.loads(self.path.read_text(encoding="utf-8"))
        except FileNotFoundError:
            return
        except (OSError, ValueError) as exc:
            _log(f"store unreadable, starting empty ({type(exc).__name__})")

            return

        now = self.clock()
        ended = []

        for record in stored.get("subscriptions", ()):
            if not isinstance(record, dict) or "id" not in record:
                continue

            if record.get("expires_at", 0) <= now:
                continue

            if record.get("principal") != self.principal \
                    or record.get("arguments", {}).get("group") not in self.groups:
                ended.append(record)

                continue

            self.subscriptions[record["id"]] = record

        for entry in stored.get("verified", ()):
            if entry.get("principal") == self.principal and entry.get("until", 0) > now:
                self.verified[(entry["principal"], entry["url"])] = entry["until"]

        for record in ended:
            self._terminate(record, "access revoked")

        if ended or len(self.subscriptions) != len(stored.get("subscriptions", ())):
            with self.lock:
                self._save_locked()

        _log(f"loaded {len(self.subscriptions)} subscription(s), "
             f"terminated {len(ended)}")

    def _save_locked(self):
        """Atomically, readable by the bridge's user only: the secrets are
        in it, and the bridge needs them to sign after a restart."""

        self.path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        now = self.clock()
        self.verified = {key: until for key, until in self.verified.items()
                         if until > now}
        stored = {"version": 1,
                  "subscriptions": list(self.subscriptions.values()),
                  "verified": [{"principal": p, "url": u, "until": until}
                               for (p, u), until in self.verified.items()]}
        temporary = self.path.with_name(self.path.name + ".tmp")
        fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)

        with os.fdopen(fd, "w", encoding="utf-8") as stream:
            json.dump(stored, stream, indent=1)
            stream.flush()
            os.fsync(stream.fileno())

        os.replace(temporary, self.path)

    def _live_locked(self, sub_id, now):
        record = self.subscriptions.get(sub_id)

        if record is None:
            return None

        if record["expires_at"] <= now:
            del self.subscriptions[sub_id]
            self._save_locked()
            _log(f"{sub_id} expired")

            return None

        # Access is checked again at each delivery: the principal and the
        # group must still be those the operator authorized.

        if record["principal"] != self.principal \
                or record["arguments"]["group"] not in self.groups:
            return None

        return record

    def _keys_locked(self, record, now):
        keys = [bridge_webhooks.parse_secret(record["secret"])]

        if record.get("previous_secret") and record.get("previous_until", 0) > now:
            keys.append(bridge_webhooks.parse_secret(record["previous_secret"]))

        return keys

    # ── requests ─────────────────────────────────────────────────────

    def capabilities(self):
        """What initialize and server/discover announce: the extension key,
        and the bare 'events' ChatGPT reads."""

        return {"events": {}, "extensions": {EXTENSION: {}}}

    def handle(self, method, params, principal):
        if method == "events/list":
            return {"resultType": "complete", "events": catalog(self.groups)}

        if method in ("events/poll", "events/stream"):
            raise EventError(UNSUPPORTED, "Unsupported",
                             {"feature": "deliveryMode",
                              "value": "poll" if method == "events/poll" else "push"})

        if principal is None or principal != self.principal:
            raise EventError(FORBIDDEN, "Forbidden",
                             {"reason": "an authenticated principal is required"})

        if method == "events/subscribe":
            return self.subscribe(params, principal)

        if method == "events/unsubscribe":
            return self.unsubscribe(params, principal)

        raise EventError(-32601, "Method not found")

    def _arguments(self, params):
        if params.get("name") != EVENT_NAME:
            raise EventError(NOT_FOUND, "NotFound", {"kind": "event"})

        arguments = params.get("arguments", {})

        if arguments is None:
            arguments = {}

        if not isinstance(arguments, dict) or set(arguments) - {"group", "session"}:
            raise EventError(INVALID_PARAMS, "arguments may name only group and session")

        group, session = arguments.get("group"), arguments.get("session")

        if not isinstance(group, str) or not GROUP.match(group):
            raise EventError(INVALID_PARAMS, "arguments.group is required")

        if session is not None and (not isinstance(session, str)
                                    or not SESSION.match(session)):
            raise EventError(INVALID_PARAMS, "arguments.session is not a session id")

        return {key: value for key, value in (("group", group), ("session", session))
                if value is not None}

    def _url(self, delivery):
        if not isinstance(delivery, dict):
            raise EventError(INVALID_PARAMS, "delivery is required")

        try:
            bridge_webhooks.check_callback_url(delivery.get("url"), self.callback_hosts)
        except ValueError as exc:
            raise EventError(INVALID_PARAMS, str(exc)) from None

        return delivery["url"]

    def _ttl(self, params):
        if "ttlMs" not in params:
            return DEFAULT_TTL

        ttl = params["ttlMs"]

        # No expiry is never granted: the longest finite lifetime instead.

        if ttl is None:
            return MAX_TTL

        if isinstance(ttl, bool) or not isinstance(ttl, (int, float)) or ttl < 0:
            raise EventError(INVALID_PARAMS, "ttlMs must be a number of milliseconds")

        return min(MAX_TTL, max(MIN_TTL, ttl / 1000.0))

    def subscribe(self, params, principal):
        arguments = self._arguments(params)
        delivery = params.get("delivery")

        if isinstance(delivery, dict) and delivery.get("mode", "webhook") != "webhook":
            raise EventError(UNSUPPORTED, "Unsupported",
                             {"feature": "deliveryMode", "value": str(delivery.get("mode"))[:32]})

        url = self._url(delivery)

        try:
            key = bridge_webhooks.parse_secret(delivery.get("secret"))
        except ValueError as exc:
            raise EventError(INVALID_PARAMS, str(exc)) from None

        ttl = self._ttl(params)

        if arguments["group"] not in self.groups:
            raise EventError(FORBIDDEN, "Forbidden",
                             {"reason": "not a supervision group the operator authorized"})

        if "session" in arguments \
                and self._session_group(arguments["session"]) != arguments["group"]:
            raise EventError(FORBIDDEN, "Forbidden",
                             {"reason": "not a supervised session of this group"})

        sub_id = subscription_id(principal, url, EVENT_NAME, arguments)
        now = self.clock()

        with self.lock:
            existing = self._live_locked(sub_id, now)
            verified = self.verified.get((principal, url), 0) > now

            if existing is None and len(self.subscriptions) >= MAX_SUBSCRIPTIONS:
                raise EventError(RESOURCE_EXHAUSTED, "ResourceExhausted",
                                 {"limit": "subscriptions", "max": MAX_SUBSCRIPTIONS})

        # The handshake goes out with no lock held: it may take seconds.

        if not verified:
            self._verify(url, key, sub_id, now)

        with self.lock:
            record = self.subscriptions.get(sub_id)
            refresh = record is not None

            if record is None:
                record = {"id": sub_id, "principal": principal, "name": EVENT_NAME,
                          "arguments": arguments, "url": url, "created_at": now}
                self.subscriptions[sub_id] = record
            elif record["secret"] != delivery["secret"]:
                record["previous_secret"] = record["secret"]
                record["previous_until"] = now + ROTATION_GRACE

            record["secret"] = delivery["secret"]
            record["expires_at"] = now + ttl
            record["active"] = True
            if not verified:
                self.verified[(principal, url)] = now + VERIFIED_FOR

            self._save_locked()
            status = self._status_locked(record) if refresh else None

        _log(f"{'refresh' if refresh else 'subscribe'} {sub_id} "
             f"group={arguments['group']} ttl={int(ttl)}s")
        result = {"resultType": "complete", "id": sub_id,
                  "refreshBefore": iso(now + ttl), "cursor": None,
                  "truncated": False}

        if status:
            result["deliveryStatus"] = status

        return result

    def _status_locked(self, record):
        status = {"active": record.get("active", True)}

        for field in ("lastDeliveryAt", "lastError", "failedSince"):
            if record.get(field) is not None:
                status[field] = record[field]

        return status

    def unsubscribe(self, params, principal):
        arguments = self._arguments(params)
        delivery = params.get("delivery")

        if not isinstance(delivery, dict) or not isinstance(delivery.get("url"), str):
            raise EventError(INVALID_PARAMS, "delivery.url is required")

        sub_id = subscription_id(principal, delivery["url"], EVENT_NAME, arguments)

        # Idempotent, as ChatGPT calls it: no subscription is already gone.

        with self.lock:
            if self.subscriptions.pop(sub_id, None) is not None:
                self._save_locked()
                _log(f"unsubscribe {sub_id}")

        return {"resultType": "complete"}

    def _verify(self, url, key, sub_id, now):
        """The signed challenge the endpoint must echo before anything else
        is sent to it; a failure is told as a category only."""

        host = bridge_webhooks.check_callback_url(url).hostname

        with self.lock:
            recent = self._verifications[host]

            while recent and recent[0] < now - 60:
                recent.popleft()

            if len(recent) >= VERIFICATIONS_PER_MINUTE:
                raise EventError(RESOURCE_EXHAUSTED, "ResourceExhausted",
                                 {"limit": "verifications",
                                  "max": VERIFICATIONS_PER_MINUTE})

            recent.append(now)

        challenge = secrets.token_urlsafe(32)
        body = encode({"type": "verification", "challenge": challenge})
        headers = bridge_webhooks.signed_headers(
            [key], f"msg_verification_{secrets.token_hex(12)}", sub_id, body)

        try:
            _, answer = self.transport.post(url, body, headers)
        except bridge_webhooks.DeliveryError as exc:
            reason = exc.category if exc.category != bridge_webhooks.HTTP_4XX \
                and exc.category != bridge_webhooks.HTTP_5XX \
                else bridge_webhooks.CHALLENGE_FAILED
            _log(f"verification {sub_id} failed: {reason}")

            raise EventError(CALLBACK_ENDPOINT_ERROR, "CallbackEndpointError",
                             {"reason": reason}) from None

        try:
            echoed = json.loads(answer).get("challenge")
        except (ValueError, AttributeError):
            echoed = None

        if not isinstance(echoed, str) \
                or not hmac.compare_digest(echoed.encode(), challenge.encode()):
            _log(f"verification {sub_id} failed: {bridge_webhooks.CHALLENGE_FAILED}")

            raise EventError(CALLBACK_ENDPOINT_ERROR, "CallbackEndpointError",
                             {"reason": bridge_webhooks.CHALLENGE_FAILED})

    # ── delivery ─────────────────────────────────────────────────────

    def publish(self, tracker_event):
        """A turn ended. Called under the session's lock: it only schedules
        the fan-out, and never waits."""

        if tracker_event.get("group") not in self.groups:
            return False

        return self.dispatcher.schedule(lambda: self._fan_out(dict(tracker_event)))

    def _fan_out(self, tracker_event):
        body = encode(occurrence(tracker_event))
        message_id = event_id(tracker_event)
        now = self.clock()

        with self.lock:
            targets = []

            for sub_id in list(self.subscriptions):
                record = self._live_locked(sub_id, now)

                if record is None:
                    continue

                arguments = record["arguments"]

                if arguments["group"] != tracker_event["group"] or \
                        arguments.get("session", tracker_event["session"]) \
                        != tracker_event["session"]:
                    continue

                # One delivery per subscription and event, however often the
                # end was published.

                if (sub_id, message_id) in self._sent:
                    continue

                self._sent[(sub_id, message_id)] = True

                while len(self._sent) > DEDUPE_LIMIT:
                    self._sent.popitem(last=False)

                targets.append(sub_id)

        for sub_id in targets:
            delivery = _Delivery(sub_id, message_id, body, "event")

            if not self.dispatcher.schedule(lambda d=delivery: self._attempt(d)):
                _log(f"{sub_id} {message_id} dropped: schedule full")

    def _terminate(self, record, reason):
        body = encode({"type": "terminated",
                       "error": {"code": FORBIDDEN, "message": "Forbidden",
                                 "data": {"reason": reason}}})
        fixed = {"url": record["url"], "secret": record["secret"]}
        delivery = _Delivery(record["id"], f"msg_terminated_{secrets.token_hex(12)}",
                             body, "terminated", fixed=fixed)
        self.dispatcher.schedule(lambda: self._attempt(delivery))

    def _attempt(self, delivery):
        now = self.clock()

        with self.lock:
            if delivery.fixed is not None:
                url = delivery.fixed["url"]
                keys = [bridge_webhooks.parse_secret(delivery.fixed["secret"])]
                record = None
            else:
                record = self._live_locked(delivery.sub_id, now)

                if record is None:
                    self.abandoned += 1
                    _log(f"{delivery.sub_id} {delivery.message_id} abandoned: "
                         "no live subscription")

                    return

                url, keys = record["url"], self._keys_locked(record, now)

        delivery.attempts += 1
        headers = bridge_webhooks.signed_headers(keys, delivery.message_id,
                                                 delivery.sub_id, delivery.body)

        try:
            self.transport.post(url, delivery.body, headers)
        except bridge_webhooks.DeliveryError as exc:
            self._failed(delivery, record, exc, now)

            return

        with self.lock:
            if record is not None:
                record["lastDeliveryAt"] = iso(now)
                record["lastError"] = None
                record["failedSince"] = None

            self.delivered += 1

        _log(f"{delivery.sub_id} {delivery.label} {delivery.message_id} "
             f"delivered (attempt {delivery.attempts})")

    def _failed(self, delivery, record, error, now):
        with self.lock:
            if record is not None:
                record["lastError"] = error.category
                record["failedSince"] = record.get("failedSince") or iso(now)

        # 410 and 413 are final for this delivery; the rest is retried,
        # a bounded number of times.

        final = getattr(error, "status", None) in (410, 413)
        retry = not final and delivery.attempts <= len(self.backoff)
        _log(f"{delivery.sub_id} {delivery.label} {delivery.message_id} attempt "
             f"{delivery.attempts} failed: {error.category}"
             f"{'' if retry else ', abandoned'}")

        if retry:
            self.dispatcher.schedule(lambda: self._attempt(delivery),
                                     delay=self.backoff[delivery.attempts - 1])
        else:
            with self.lock:
                self.abandoned += 1

    def status(self):
        with self.lock:
            return {"subscriptions": len(self.subscriptions),
                    "delivered": self.delivered, "abandoned": self.abandoned,
                    "dropped": self.dispatcher.dropped,
                    "pending": self.dispatcher.pending()}

    def close(self, drain=3.0):
        """The ends of the sessions the bridge just stopped get a short
        chance to leave; what is still due later is dropped."""

        self.dispatcher.idle(drain)
        self.dispatcher.close()
