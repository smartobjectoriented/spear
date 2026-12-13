"""MCP Events on the bridge: subscriptions, signed webhooks, end to end.

Three levels. The webhook primitives (secret, signature, callback URL, the
address check) on their own; the event service with a scripted transport and
a clock the test moves; and the whole path -- a simulated MCP subscriber on
the bridge's HTTP endpoint, the fake SPEAR session, and an HTTPS webhook
receiver that verifies what it gets as ChatGPT would (Standard Webhooks,
challenge echo, deduplication) -- where the decisive case is a turn whose end
reaches the receiver with no MCP call after the send.
"""

from __future__ import annotations

import base64
import hashlib
import hmac
import json
import os
import shutil
import ssl
import stat
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from bridge import bridge_events, bridge_subscriptions as subs, bridge_webhooks as hooks  # noqa: E402
from bridge import chatgpt_bridge as bridge_module  # noqa: E402
from tests.test_chatgpt_bridge import FAKE_CHAT  # noqa: E402

PRINCIPAL = subs.principal_for("s3cret")
URL = "https://receiver.example.com/hooks/cb_1"


def secret(fill=b"k"):
    return "whsec_" + base64.b64encode(fill * 32).decode()


def verify(secrets_, headers, body, tolerance=300):
    """The receiver's side of Standard Webhooks, written apart from the
    bridge's: any listed signature under any known secret, a fresh stamp."""

    message_id = headers["webhook-id"]
    stamp = headers["webhook-timestamp"]

    if abs(time.time() - int(stamp)) > tolerance:
        return False

    signed = f"{message_id}.{stamp}.".encode() + body
    given = [part.split(",", 1)[1] for part in headers["webhook-signature"].split(" ")
             if part.startswith("v1,")]

    for value in secrets_:
        key = base64.b64decode(value[len("whsec_"):])
        expected = base64.b64encode(hmac.new(key, signed, hashlib.sha256).digest()).decode()

        if any(hmac.compare_digest(expected, sig) for sig in given):
            return True

    return False


class FakeTransport:
    """Records every POST; answers a verification with its challenge, and
    events with the next scripted status (default 200)."""

    def __init__(self):
        self.posts = []
        self.script = []
        self.echo = True
        self.lock = threading.Lock()
        self.delay = 0

    def post(self, url, body, headers):
        if self.delay:
            time.sleep(self.delay)

        with self.lock:
            self.posts.append((url, body, dict(headers)))
            message = json.loads(body)

            if message.get("type") == "verification":
                if self.script and isinstance(self.script[0], str):
                    raise hooks.DeliveryError(self.script.pop(0))

                answer = {"challenge": message["challenge"] if self.echo else "nope"}

                return 200, json.dumps(answer).encode()

            status = self.script.pop(0) if self.script else 200

        if isinstance(status, str):
            raise hooks.DeliveryError(status)

        if not 200 <= status < 300:
            error = hooks.DeliveryError(hooks.HTTP_5XX if status >= 500 else hooks.HTTP_4XX)
            error.status = status
            raise error

        return status, b""

    def of(self, kind):
        with self.lock:
            return [(u, json.loads(b), h, b) for u, b, h in self.posts
                    if json.loads(b).get("type", "event") == kind]


def turn_event(session="s1", group="sup", turn=1):
    tracker = bridge_events.TurnTracker(session, group=group,
                                        clock=lambda moment: "2026-12-05T10:00:00+01:00")

    for _ in range(turn):
        tracker.start_turn()
        event = tracker.finish(bridge_events.OUTCOME_IDLE)

    return event


class PrimitivesTest(unittest.TestCase):
    def test_a_secret_is_whsec_and_24_to_64_bytes(self):
        self.assertEqual(32, len(hooks.parse_secret(secret())))
        self.assertEqual(24, len(hooks.parse_secret(
            "whsec_" + base64.b64encode(b"x" * 24).decode())))

        for wrong in (None, "", base64.b64encode(b"k" * 32).decode(),
                      "whsec_not*base64", "whsec_" + base64.b64encode(b"k" * 23).decode(),
                      "whsec_" + base64.b64encode(b"k" * 65).decode()):
            with self.assertRaises(ValueError):
                hooks.parse_secret(wrong)

    def test_the_signature_is_standard_webhooks(self):
        # The Standard Webhooks reference vector.

        key = hooks.parse_secret("whsec_MfKQ9r8GKYqrTwjUPD8ILPZIo2LaLaSw")
        value = hooks.sign([key], "msg_p5jXN8AQM9LWM0D4loKWxJek", "1614265330",
                           b'{"test": 2432232314}')

        self.assertEqual("v1,g0hM9SsE+OTPJTGt/tmIKtSyZlE3uFJELVlNIOLJ1OE=", value)

    def test_a_rotation_signs_with_both_keys(self):
        old, new = secret(b"o"), secret(b"n")
        body = b'{"a":1}'
        headers = hooks.signed_headers([hooks.parse_secret(new), hooks.parse_secret(old)],
                                       "evt_1", "sub_1", body)

        self.assertEqual(2, len(headers["webhook-signature"].split(" ")))
        self.assertTrue(verify([old], headers, body))
        self.assertTrue(verify([new], headers, body))
        self.assertFalse(verify([secret(b"x")], headers, body))
        self.assertEqual("sub_1", headers["X-MCP-Subscription-Id"])

    def test_a_callback_url_is_plain_https(self):
        hooks.check_callback_url("https://a.example.com/x?y=1")

        for wrong in ("http://a.example.com/x", "https:///x", "ftp://a/x",
                      "https://user:pw@a.example.com/x", "https://a.example.com/x#f",
                      "https://a.example.com/a b", "https://a.example.com:99999/",
                      "https://a.example.com/" + "x" * 3000, None):
            with self.assertRaises(ValueError, msg=wrong):
                hooks.check_callback_url(wrong)

    def test_the_operator_may_restrict_callback_hosts(self):
        hosts = ("chatgpt.com", ".openai.com")
        hooks.check_callback_url("https://chatgpt.com/x", hosts)
        hooks.check_callback_url("https://hooks.openai.com/x", hosts)

        for wrong in ("https://evilchatgpt.com/x", "https://openai.com.evil.io/x"):
            with self.assertRaises(ValueError):
                hooks.check_callback_url(wrong, hosts)

    def test_only_global_addresses_are_delivered_to(self):
        for blocked in ("127.0.0.1", "10.1.2.3", "172.16.0.1", "192.168.1.1",
                        "169.254.169.254", "100.64.0.1", "0.0.0.0", "224.0.0.1",
                        "::1", "fc00::1", "fe80::1", "::ffff:127.0.0.1", "::"):
            self.assertFalse(hooks.address_allowed(blocked), blocked)

        for public in ("8.8.8.8", "2001:4860:4860::8888"):
            self.assertTrue(hooks.address_allowed(public), public)

        self.assertTrue(hooks.address_allowed("127.0.0.1", allow_private=True))
        self.assertFalse(hooks.address_allowed("0.0.0.0", allow_private=True))

    def test_every_connection_checks_the_answer_again(self):
        """DNS rebinding: a name public at subscribe and private at delivery
        is refused at delivery; a mixed answer is refused whole."""

        answers = [["93.184.216.34"], ["127.0.0.1"], ["93.184.216.34", "10.0.0.1"]]

        def resolver(host, port, type=None):
            return [(None, None, None, None, (address, port))
                    for address in answers.pop(0)]

        transport = hooks.Transport(resolver=resolver)

        self.assertEqual("93.184.216.34", transport.resolve("a.example.com", 443))

        for _ in range(2):
            with self.assertRaises(hooks.DeliveryError) as caught:
                transport.resolve("a.example.com", 443)

            self.assertEqual(hooks.CONNECTION_REFUSED, caught.exception.category)

    def test_a_literal_private_address_is_refused_before_any_connection(self):
        with self.assertRaises(hooks.DeliveryError):
            hooks.Transport().post("https://127.0.0.1:1/x", b"{}", {})

    def test_the_dispatcher_never_blocks_and_is_bounded(self):
        gate = threading.Event()
        dispatcher = hooks.Dispatcher(workers=1, limit=2)

        try:
            dispatcher.schedule(gate.wait)
            time.sleep(0.05)
            started = time.monotonic()
            results = [dispatcher.schedule(lambda: None) for _ in range(5)]

            self.assertLess(time.monotonic() - started, 0.5)
            self.assertEqual([True, True, False, False, False], results)
            self.assertEqual(3, dispatcher.dropped)
        finally:
            gate.set()
            dispatcher.close()


class ServiceTest(unittest.TestCase):
    """The service with a scripted transport and a clock the test moves."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.path = Path(self.tmp.name) / "bridge" / "events" / "subscriptions.json"
        self.now = 1_800_000_000.0
        self.transport = FakeTransport()
        self.sessions = {"s1": "sup", "s2": "sup", "o1": "other"}
        self.services = []
        self.service = self.make()

    def tearDown(self):
        for service in self.services:
            service.close()
        self.tmp.cleanup()

    def make(self, groups=("sup", "other"), principal=PRINCIPAL):
        service = subs.EventService(
            groups=groups, path=self.path, principal=principal,
            transport=self.transport, clock=lambda: self.now,
            dispatcher=hooks.Dispatcher(workers=2), backoff=(0.01, 0.01, 0.01, 0.01))
        service.attach(self.sessions.get)
        self.services.append(service)

        return service

    def subscribe(self, arguments=None, url=URL, key=None, service=None, **extra):
        params = {"name": "spear.turn.finished",
                  "arguments": {"group": "sup"} if arguments is None else arguments,
                  "delivery": {"mode": "webhook", "url": url, "secret": key or secret()},
                  "cursor": None, **extra}

        return (service or self.service).handle("events/subscribe", params, PRINCIPAL)

    def error(self, call, *args):
        with self.assertRaises(subs.EventError) as caught:
            call(*args)

        return caught.exception

    def deliver(self, event, service=None):
        (service or self.service).publish(event)
        (service or self.service).dispatcher.idle(5)

    def test_the_catalog_offers_one_webhook_event_for_the_authorized_groups(self):
        listed = self.service.handle("events/list", {}, PRINCIPAL)
        event = listed["events"][0]

        self.assertEqual("complete", listed["resultType"])
        self.assertEqual(["spear.turn.finished"], [e["name"] for e in listed["events"]])
        self.assertEqual(["webhook"], event["delivery"])
        self.assertEqual(["other", "sup"], event["inputSchema"]["properties"]["group"]["enum"])
        self.assertEqual(["group"], event["inputSchema"]["required"])
        self.assertFalse(event["payloadSchema"]["additionalProperties"])

    def test_a_subscription_needs_the_principal(self):
        params = {"name": "spear.turn.finished", "arguments": {"group": "sup"},
                  "delivery": {"mode": "webhook", "url": URL, "secret": secret()}}

        for principal in (None, subs.principal_for("another token")):
            error = self.error(self.service.handle, "events/subscribe", params, principal)
            self.assertEqual(subs.FORBIDDEN, error.code)

        error = self.error(self.service.handle, "events/unsubscribe", params, None)
        self.assertEqual(subs.FORBIDDEN, error.code)
        self.assertEqual([], self.transport.posts)

    def test_only_an_authorized_group_or_one_of_its_sessions(self):
        self.assertEqual(subs.FORBIDDEN,
                         self.error(self.subscribe, {"group": "nobody"}).code)
        self.assertEqual(subs.FORBIDDEN,
                         self.error(self.subscribe, {"group": "sup", "session": "o1"}).code)
        self.assertEqual(subs.FORBIDDEN,
                         self.error(self.subscribe, {"group": "sup", "session": "gone"}).code)
        self.assertEqual([], self.transport.posts)
        self.assertTrue(self.subscribe({"group": "sup", "session": "s1"})["id"])

    def test_malformed_requests_are_refused_before_any_post(self):
        cases = [
            ({"arguments": {"group": "sup", "extra": 1}}, subs.INVALID_PARAMS),
            ({"arguments": {}}, subs.INVALID_PARAMS),
            ({"arguments": {"group": "sup", "session": "../x"}}, subs.INVALID_PARAMS),
            ({"url": "http://receiver.example.com/x"}, subs.INVALID_PARAMS),
            ({"key": "whsec_short"}, subs.INVALID_PARAMS),
            ({"ttlMs": "soon"}, subs.INVALID_PARAMS),
            ({"ttlMs": True}, subs.INVALID_PARAMS),
        ]

        for change, code in cases:
            arguments = change.pop("arguments", None)
            self.assertEqual(code, self._code(arguments, change), change)

        unknown = {"name": "spear.other", "arguments": {"group": "sup"},
                   "delivery": {"mode": "webhook", "url": URL, "secret": secret()}}
        self.assertEqual(subs.NOT_FOUND, self.error(
            self.service.handle, "events/subscribe", unknown, PRINCIPAL).code)
        push = dict(unknown, name="spear.turn.finished",
                    delivery={"mode": "push", "url": URL, "secret": secret()})
        self.assertEqual(subs.UNSUPPORTED, self.error(
            self.service.handle, "events/subscribe", push, PRINCIPAL).code)
        self.assertEqual(subs.UNSUPPORTED, self.error(
            self.service.handle, "events/poll", unknown, PRINCIPAL).code)
        self.assertEqual([], self.transport.posts)

    def _code(self, arguments, change):
        try:
            self.subscribe(arguments, url=change.get("url", URL), key=change.get("key"),
                           **({"ttlMs": change["ttlMs"]} if "ttlMs" in change else {}))
        except subs.EventError as exc:
            return exc.code

        return None

    def test_the_callback_echoes_a_signed_challenge_before_anything_else(self):
        key = secret()
        result = self.subscribe(key=key)
        posts = self.transport.of("verification")

        self.assertEqual(1, len(posts))
        url, body, headers, raw = posts[0]
        self.assertEqual(URL, url)
        self.assertEqual(result["id"], headers["X-MCP-Subscription-Id"])
        self.assertTrue(headers["webhook-id"].startswith("msg_verification_"))
        self.assertTrue(verify([key], headers, raw))
        self.assertGreaterEqual(len(body["challenge"]), 32)
        self.assertEqual({"resultType", "id", "refreshBefore", "cursor", "truncated"},
                         set(result))
        self.assertTrue(result["id"].startswith("sub_"))
        self.assertIsNone(result["cursor"])
        self.assertFalse(result["truncated"])

    def test_a_failed_challenge_creates_nothing(self):
        self.transport.echo = False
        error = self.error(self.subscribe)

        self.assertEqual(subs.CALLBACK_ENDPOINT_ERROR, error.code)
        self.assertEqual({"reason": "challenge_failed"}, error.data)
        self.assertEqual({}, self.service.subscriptions)

        self.transport.echo = True
        self.transport.script = [hooks.TIMEOUT_ERROR]
        self.assertEqual({"reason": "timeout"}, self.error(self.subscribe).data)

    def test_verification_is_rate_limited_per_host(self):
        self.transport.echo = False

        for _ in range(subs.VERIFICATIONS_PER_MINUTE):
            self.assertEqual(subs.CALLBACK_ENDPOINT_ERROR, self.error(self.subscribe).code)

        self.assertEqual(subs.RESOURCE_EXHAUSTED, self.error(self.subscribe).code)
        self.now += 61
        self.assertEqual(subs.CALLBACK_ENDPOINT_ERROR, self.error(self.subscribe).code)

    def test_subscribe_is_idempotent_and_its_id_deterministic(self):
        first = self.subscribe({"group": "sup", "session": "s1"})
        second = self.subscribe({"session": "s1", "group": "sup"})
        other = self.subscribe({"group": "sup"})

        self.assertEqual(first["id"], second["id"])
        self.assertNotEqual(first["id"], other["id"])
        self.assertEqual(2, len(self.service.subscriptions))
        self.assertEqual(1, len(self.transport.of("verification")),
                         "verification is cached per principal and URL")
        self.assertEqual({"active": True}, second["deliveryStatus"])
        self.assertNotIn("deliveryStatus", first)

    def test_the_grant_is_finite_and_bounded(self):
        def granted(**ttl):
            result = self.subscribe(**ttl)
            moment = time.mktime(time.strptime(result["refreshBefore"],
                                               "%Y-%m-%dT%H:%M:%SZ")) - time.timezone
            return round(moment - self.now)

        self.assertEqual(subs.DEFAULT_TTL, granted())
        self.assertEqual(600, granted(ttlMs=600000))
        self.assertEqual(subs.MIN_TTL, granted(ttlMs=1))
        self.assertEqual(subs.MAX_TTL, granted(ttlMs=10 ** 12))
        self.assertEqual(subs.MAX_TTL, granted(ttlMs=None))

    def test_an_event_reaches_the_matching_subscriptions_signed_once_each(self):
        key = secret()
        mine = self.subscribe({"group": "sup", "session": "s1"}, key=key)
        group = self.subscribe({"group": "sup"}, url=URL + "g")
        self.subscribe({"group": "other"}, url=URL + "o")
        event = turn_event()

        self.deliver(event)
        self.deliver(event)
        self.deliver(turn_event(session="s2"))

        events = self.transport.of("event")
        by_sub = {}

        for _, body, headers, raw in events:
            by_sub.setdefault(headers["X-MCP-Subscription-Id"], []).append(body)

        self.assertEqual(1, len(by_sub[mine["id"]]), "deduplicated, filtered")
        self.assertEqual(2, len(by_sub[group["id"]]))
        self.assertEqual(2, len(by_sub))

        _, body, headers, raw = next(e for e in events
                                     if e[2]["X-MCP-Subscription-Id"] == mine["id"])
        self.assertTrue(verify([key], headers, raw))
        self.assertEqual(body["eventId"], headers["webhook-id"])
        self.assertRegex(body["eventId"], r"^evt_[0-9a-f]{32}$")
        self.assertEqual("spear.turn.finished", body["name"])
        self.assertEqual("2026-12-05T10:00:00+01:00", body["timestamp"])
        self.assertIsNone(body["cursor"])
        self.assertNotIn("type", body)

    def test_the_payload_matches_its_schema_and_carries_metadata_only(self):
        self.subscribe()
        event = dict(turn_event(), message="secret prompt", console="output",
                     reasoning="thoughts", task_id="T-1")
        self.deliver(event)
        _, body, _, raw = self.transport.of("event")[0]
        schema = subs.PAYLOAD_SCHEMA

        self.assertLessEqual(set(body["data"]), set(schema["properties"]))
        self.assertLessEqual(set(schema["required"]), set(body["data"]))
        self.assertEqual("T-1", body["data"]["task_id"])

        for leaked in (b"secret prompt", b"output", b"thoughts"):
            self.assertNotIn(leaked, raw)

        self.assertLessEqual(len(raw), hooks.MAX_BODY)

    def test_a_failing_endpoint_is_retried_boundedly_with_one_webhook_id(self):
        self.subscribe()
        self.transport.script = [503, hooks.TIMEOUT_ERROR, 200]
        self.deliver(turn_event())
        self._settle()
        attempts = self.transport.of("event")

        self.assertEqual(3, len(attempts))
        self.assertEqual(1, len({h["webhook-id"] for _, _, h, _ in attempts}))
        status = self.subscribe()["deliveryStatus"]
        self.assertIn("lastDeliveryAt", status)
        self.assertNotIn("lastError", status)

        self.transport.script = [500] * 10
        self.deliver(turn_event(turn=2))
        self._settle()

        self.assertEqual(3 + len(self.service.backoff) + 1, len(self.transport.of("event")))
        status = self.subscribe()["deliveryStatus"]
        self.assertEqual("http_5xx", status["lastError"])
        self.assertIn("failedSince", status)

    def test_410_and_413_are_not_retried(self):
        self.subscribe()

        for code, turn in ((410, 1), (413, 2)):
            self.transport.script = [code, 200]
            self.deliver(turn_event(turn=turn))
            self._settle()

        self.assertEqual(2, len(self.transport.of("event")))

    def _settle(self):
        for _ in range(100):
            if self.service.dispatcher.pending() == 0:
                return
            time.sleep(0.02)

    def test_a_rotated_secret_is_signed_with_both_for_a_grace_window(self):
        old, new = secret(b"o"), secret(b"n")
        self.subscribe(key=old)
        self.subscribe(key=new)
        self.deliver(turn_event())
        _, _, headers, raw = self.transport.of("event")[-1]

        self.assertTrue(verify([old], headers, raw))
        self.assertTrue(verify([new], headers, raw))

        self.now += subs.ROTATION_GRACE + 1
        self.subscribe(key=new)
        self.deliver(turn_event(turn=2))
        _, _, headers, raw = self.transport.of("event")[-1]

        self.assertFalse(verify([old], headers, raw))
        self.assertTrue(verify([new], headers, raw))

    def test_an_expired_subscription_gets_nothing(self):
        self.subscribe(ttlMs=120000)
        self.now += 121
        self.deliver(turn_event())

        self.assertEqual([], self.transport.of("event"))
        self.assertEqual({}, self.service.subscriptions)

    def test_unsubscribe_is_idempotent_and_ends_delivery(self):
        self.subscribe()
        params = {"name": "spear.turn.finished", "arguments": {"group": "sup"},
                  "delivery": {"mode": "webhook", "url": URL}}

        self.assertEqual({"resultType": "complete"},
                         self.service.handle("events/unsubscribe", params, PRINCIPAL))
        self.assertEqual({"resultType": "complete"},
                         self.service.handle("events/unsubscribe", params, PRINCIPAL))
        self.deliver(turn_event())
        self.assertEqual([], self.transport.of("event"))

    def test_subscriptions_survive_a_restart_in_a_private_file(self):
        result = self.subscribe()
        mode = stat.S_IMODE(os.stat(self.path).st_mode)

        self.assertEqual(0o600, mode)
        self.assertEqual(0o700, stat.S_IMODE(os.stat(self.path.parent).st_mode))
        self.service.close()

        again = self.make()
        self.assertIn(result["id"], again.subscriptions)
        self.deliver(turn_event(), service=again)
        self.assertEqual(1, len(self.transport.of("event")))
        self.subscribe(service=again)
        self.assertEqual(1, len(self.transport.of("verification")),
                         "verification persisted with the subscription")

    def test_a_restart_that_revokes_access_terminates_the_subscription(self):
        for groups, principal in ((("other",), PRINCIPAL),
                                  (("sup", "other"), subs.principal_for("rotated"))):
            self.subscribe(service=self.make())
            before = len(self.transport.of("terminated"))
            service = self.make(groups=groups, principal=principal)
            service.dispatcher.idle(5)

            self.assertEqual({}, service.subscriptions)
            terminated = self.transport.of("terminated")[before:]
            self.assertEqual(1, len(terminated))
            _, body, headers, raw = terminated[0]
            self.assertEqual(subs.FORBIDDEN, body["error"]["code"])
            self.assertTrue(headers["webhook-id"].startswith("msg_terminated_"))
            self.assertTrue(verify([secret()], headers, raw))
            self.deliver(turn_event(group=groups[0]), service=service)
            self.assertEqual([], self.transport.of("event"))

    def test_publish_does_not_wait_for_a_slow_endpoint(self):
        self.subscribe()
        self.transport.delay = 0.5
        started = time.monotonic()

        for turn in range(1, 6):
            self.service.publish(turn_event(turn=turn))

        self.assertLess(time.monotonic() - started, 0.1)
        self.transport.delay = 0
        self.service.dispatcher.idle(10)

    def test_an_event_of_an_unsupervised_session_goes_nowhere(self):
        self.subscribe()
        tracker = bridge_events.TurnTracker("s9")
        tracker.start_turn()

        self.assertFalse(self.service.publish(tracker.finish(bridge_events.OUTCOME_IDLE)))


class ProtocolTest(unittest.TestCase):
    """events/* through respond(), as the HTTP handler calls it."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        base = Path(self.tmp.name)
        (base / "work").mkdir()
        launcher = base / "fake-chat"
        launcher.write_text(f"#!{sys.executable}\n{FAKE_CHAT}")
        launcher.chmod(0o755)
        self.transport = FakeTransport()
        self.service = subs.EventService(groups={"sup"}, path=base / "subs.json",
                                         principal=PRINCIPAL, transport=self.transport)
        kwargs = dict(launcher=launcher, roots=[base / "work"], state_dir=base / "state",
                      log_root=base / "state" / "bridge" / "sessions")
        self.bridge = bridge_module.Bridge(**kwargs, event_service=self.service)
        self.plain = bridge_module.Bridge(**kwargs)

    def tearDown(self):
        self.bridge.close()
        self.plain.close()
        self.tmp.cleanup()

    def rpc(self, method, params=None, bridge=None, principal=PRINCIPAL, headers=None,
            modern=True):
        params = dict(params or {})
        sent = {}

        if modern:
            params["_meta"] = {bridge_module.META_VERSION: "2026-07-28"}
            sent = {"mcp-protocol-version": "2026-07-28", "mcp-method": method}

        reply = bridge_module.respond(bridge or self.bridge,
                                      {"jsonrpc": "2.0", "id": 1, "method": method,
                                       "params": params}, {**sent, **(headers or {})},
                                      principal)

        return reply.status, reply.body

    def test_events_are_announced_in_both_eras_only_when_offered(self):
        _, discover = self.rpc("server/discover")
        _, initialize = self.rpc("initialize", {"protocolVersion": "2025-03-26"},
                                 modern=False)

        for caps in (discover["result"]["capabilities"],
                     initialize["result"]["capabilities"]):
            self.assertEqual({}, caps["events"])
            self.assertEqual({}, caps["extensions"][subs.EXTENSION])
            self.assertEqual({}, caps["tools"])

        _, plain = self.rpc("server/discover", bridge=self.plain)
        self.assertEqual({"tools": {}}, plain["result"]["capabilities"])
        status, body = self.rpc("events/list", bridge=self.plain)
        self.assertEqual((404, -32601), (status, body["error"]["code"]))

    def test_events_list_is_served_in_both_eras(self):
        _, modern = self.rpc("events/list")
        _, legacy = self.rpc("events/list", modern=False)

        for body in (modern, legacy):
            self.assertEqual("spear.turn.finished", body["result"]["events"][0]["name"])
            self.assertEqual("complete", body["result"]["resultType"])

    def test_the_mcp_name_header_must_match_the_event(self):
        params = {"name": "spear.turn.finished", "arguments": {"group": "sup"},
                  "delivery": {"mode": "webhook", "url": URL, "secret": secret()}}
        status, body = self.rpc("events/subscribe", params,
                                headers={"mcp-name": "spear.other"})

        self.assertEqual((400, -32020), (status, body["error"]["code"]))
        status, body = self.rpc("events/subscribe", params,
                                headers={"mcp-name": "spear.turn.finished"})
        self.assertEqual(200, status)
        self.assertTrue(body["result"]["id"].startswith("sub_"))

    def test_a_subscription_without_a_principal_is_forbidden(self):
        params = {"name": "spear.turn.finished", "arguments": {"group": "sup"},
                  "delivery": {"mode": "webhook", "url": URL, "secret": secret()}}
        _, body = self.rpc("events/subscribe", params, principal=None)

        self.assertEqual(subs.FORBIDDEN, body["error"]["code"])

    def test_the_tools_remain_and_start_session_takes_a_group(self):
        _, body = self.rpc("tools/list")
        tools = {tool["name"]: tool for tool in body["result"]["tools"]}

        self.assertEqual(14, len(tools))
        self.assertIn("group", tools["start_session"]["inputSchema"]["properties"])

    def test_only_an_authorized_group_starts_a_supervised_session(self):
        with self.assertRaises(bridge_module.ToolError):
            self.bridge.call("start_session", {"group": "nobody"})

        with self.assertRaises(bridge_module.ToolError):
            self.plain.call("start_session", {"group": "sup"})

        started = self.bridge.call("start_session", {"group": "sup"})
        self.assertEqual("sup", started["group"])
        self.assertEqual("sup", self.bridge.session_group(started["session"]))


def make_certificate(directory):
    """A throwaway certificate for localhost, or None without openssl."""

    if not shutil.which("openssl"):
        return None

    cert, key = directory / "cert.pem", directory / "key.pem"
    done = subprocess.run(
        ["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt",
         "ec_paramgen_curve:prime256v1", "-nodes", "-keyout", str(key), "-out",
         str(cert), "-days", "1", "-subj", "/CN=localhost", "-addext",
         "subjectAltName=DNS:localhost,IP:127.0.0.1"],
        capture_output=True)

    return (cert, key) if done.returncode == 0 else None


class Receiver:
    """An HTTPS webhook endpoint as ChatGPT's behaves: it verifies before it
    acts, echoes a challenge, deduplicates on webhook-id per subscription,
    and answers the next scripted status."""

    def __init__(self, cert, key):
        self.secrets = []
        self.events = []
        self.challenges = 0
        self.rejected = 0
        self.seen = set()
        self.paths = []
        self.statuses = []
        self.arrived = threading.Condition()
        receiver = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_POST(self):
                raw = self.rfile.read(int(self.headers["Content-Length"]))
                receiver.paths.append(self.path)
                headers = {k.lower(): v for k, v in self.headers.items()}

                if not verify(receiver.secrets, headers, raw):
                    receiver.rejected += 1
                    self._reply(401)

                    return

                body = json.loads(raw)

                if body.get("type") == "verification":
                    receiver.challenges += 1
                    self._reply(200, {"challenge": body["challenge"]})

                    return

                status = receiver.statuses.pop(0) if receiver.statuses else 202

                with receiver.arrived:
                    key = (headers["x-mcp-subscription-id"], headers["webhook-id"])

                    if 200 <= status < 300 and key not in receiver.seen:
                        receiver.seen.add(key)
                        receiver.events.append((headers, body))
                        receiver.arrived.notify_all()

                self._reply(status)

            def _reply(self, status, body=None):
                data = json.dumps(body).encode() if body is not None else b""
                self.send_response(status)

                if 300 <= status < 400:
                    self.send_header("Location", "/hooks/elsewhere")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        self.server.socket = context.wrap_socket(self.server.socket, server_side=True)
        self.url = f"https://localhost:{self.server.server_address[1]}/hooks/cb_e2e"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def wait(self, count, timeout=15):
        with self.arrived:
            return self.arrived.wait_for(lambda: len(self.events) >= count, timeout)

    def close(self):
        self.server.shutdown()
        self.server.server_close()


class EndToEndTest(unittest.TestCase):
    """A simulated subscriber on the bridge's MCP endpoint, the fake SPEAR
    session, and a real HTTPS receiver: subscribe, run a turn, get the event
    with no further MCP call, then unsubscribe and get nothing."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.pki = make_certificate(Path(cls.tmp.name))

        if cls.pki is None:
            raise unittest.SkipTest("openssl is needed for the test certificate")

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def setUp(self):
        base = Path(tempfile.mkdtemp(dir=self.tmp.name))
        (base / "work").mkdir()
        launcher = base / "fake-chat"
        launcher.write_text(f"#!{sys.executable}\n{FAKE_CHAT}")
        launcher.chmod(0o755)
        self.receiver = Receiver(*self.pki)
        transport = hooks.Transport(
            allow_private=True,
            context=ssl.create_default_context(cafile=str(self.pki[0])))
        self.service = subs.EventService(
            groups={"supervision"}, principal=subs.principal_for("s3cret"),
            path=base / "state" / "bridge" / "events" / "subscriptions.json",
            transport=transport, backoff=(0.05, 0.05, 0.05, 0.05))
        self.bridge = bridge_module.Bridge(
            launcher=launcher, roots=[base / "work"], state_dir=base / "state",
            log_root=base / "state" / "bridge" / "sessions", event_service=self.service)
        self.server = ThreadingHTTPServer(
            ("127.0.0.1", 0), bridge_module.make_handler(self.bridge, "s3cret"))
        self.server.daemon_threads = True
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.endpoint = f"http://127.0.0.1:{self.server.server_address[1]}/mcp"
        self.calls = []

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.bridge.close()
        self.receiver.close()

    def mcp(self, method, params=None, token="s3cret"):
        self.calls.append(method)
        params = {**(params or {}), "_meta": {
            bridge_module.META_VERSION: "2026-07-28",
            "io.modelcontextprotocol/clientCapabilities": {
                "extensions": {subs.EXTENSION: {}}}}}
        headers = {"Content-Type": "application/json", "Accept": "application/json",
                   "Authorization": f"Bearer {token}",
                   "MCP-Protocol-Version": "2026-07-28", "Mcp-Method": method}

        if "name" in params:
            headers["Mcp-Name"] = params["name"]

        request = urllib.request.Request(
            self.endpoint, method="POST", headers=headers,
            data=json.dumps({"jsonrpc": "2.0", "id": len(self.calls), "method": method,
                             "params": params}).encode())

        try:
            with urllib.request.urlopen(request, timeout=20) as response:
                return json.loads(response.read())
        except urllib.error.HTTPError as exc:
            return {"http": exc.code, **json.loads(exc.read() or b"{}")}

    def tool(self, name, arguments):
        reply = self.mcp("tools/call", {"name": name, "arguments": arguments})
        self.assertFalse(reply["result"]["isError"], reply)

        return json.loads(reply["result"]["content"][0]["text"])

    def subscription(self, key):
        return {"name": "spear.turn.finished", "arguments": {"group": "supervision"},
                "delivery": {"mode": "webhook", "url": self.receiver.url, "secret": key},
                "cursor": None, "ttlMs": 600000}

    def test_a_turn_end_reaches_the_supervisor_without_polling(self):
        discover = self.mcp("server/discover")["result"]
        self.assertIn(subs.EXTENSION, discover["capabilities"]["extensions"])
        listed = self.mcp("events/list")["result"]["events"]
        self.assertEqual(["supervision"],
                         listed[0]["inputSchema"]["properties"]["group"]["enum"])

        key = secret(b"e")
        self.receiver.secrets.append(key)
        subscribed = self.mcp("events/subscribe", self.subscription(key))["result"]
        self.assertEqual(1, self.receiver.challenges)
        self.assertTrue(subscribed["refreshBefore"].endswith("Z"))

        session = self.tool("start_session", {"group": "supervision"})["session"]
        self.receiver.statuses = [503]
        self.tool("send", {"session": session, "message": "do the thing",
                           "wait_seconds": 0})
        calls_after_send = len(self.calls)

        self.assertTrue(self.receiver.wait(1), "no event reached the receiver")
        self.assertEqual(calls_after_send, len(self.calls), "the supervisor polled")
        headers, body = self.receiver.events[0]
        self.assertEqual(subscribed["id"], headers["x-mcp-subscription-id"])
        self.assertEqual(body["eventId"], headers["webhook-id"])
        self.assertEqual("spear.turn.finished", body["name"])
        self.assertEqual({"session": session, "group": "supervision", "turn": 1,
                          "outcome": "idle", "state": "idle"},
                         {k: body["data"][k] for k in
                          ("session", "group", "turn", "outcome", "state")})
        self.assertNotIn("do the thing", json.dumps(body))
        self.assertEqual(0, self.receiver.rejected)

        # A refresh: the same id, no second challenge, a status.

        again = self.mcp("events/subscribe", self.subscription(key))["result"]
        self.assertEqual(subscribed["id"], again["id"])
        self.assertEqual(1, self.receiver.challenges)
        self.assertIn("lastDeliveryAt", again["deliveryStatus"])

        # Unsubscribed, the next turn's end goes nowhere.

        params = self.subscription(key)
        params["delivery"] = {"mode": "webhook", "url": self.receiver.url}
        params.pop("ttlMs")
        self.assertIn("result", self.mcp("events/unsubscribe", params))
        self.tool("send", {"session": session, "message": "again"})
        self.service.dispatcher.idle(5)
        time.sleep(0.3)
        self.assertEqual(1, len(self.receiver.events))

    def test_a_wrong_token_subscribes_nothing(self):
        reply = self.mcp("events/subscribe", self.subscription(secret()), token="wrong")

        self.assertEqual(401, reply["http"])
        self.assertEqual(0, self.receiver.challenges)

    def test_a_receiver_that_does_not_hold_the_secret_fails_the_subscription(self):
        reply = self.mcp("events/subscribe", self.subscription(secret(b"z")))

        self.assertEqual(subs.CALLBACK_ENDPOINT_ERROR, reply["error"]["code"])
        self.assertEqual("challenge_failed", reply["error"]["data"]["reason"])
        self.assertEqual(1, self.receiver.rejected)

    def test_a_private_receiver_is_refused_without_the_operator_flag(self):
        self.service.transport = hooks.Transport(
            context=ssl.create_default_context(cafile=str(self.pki[0])))
        key = secret(b"p")
        self.receiver.secrets.append(key)
        reply = self.mcp("events/subscribe", self.subscription(key))

        self.assertEqual(subs.CALLBACK_ENDPOINT_ERROR, reply["error"]["code"])
        self.assertEqual("connection_refused", reply["error"]["data"]["reason"])
        self.assertEqual(0, self.receiver.challenges)

    def test_a_redirect_is_not_followed(self):
        key = secret(b"r")
        self.receiver.secrets.append(key)
        self.mcp("events/subscribe", self.subscription(key))
        session = self.tool("start_session", {"group": "supervision"})["session"]
        self.receiver.statuses = [302] * 5
        self.tool("send", {"session": session, "message": "x"})

        self.assertFalse(self.receiver.wait(1, timeout=2))
        self.assertNotIn("/hooks/elsewhere", self.receiver.paths)
        self.assertEqual(1 + 5, len(self.receiver.paths), "challenge, then 5 attempts")


if __name__ == "__main__":
    unittest.main()
