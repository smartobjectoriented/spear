"""Signed webhook delivery for the bridge's MCP event subscriptions.

What leaves the bridge for a subscriber's callback URL, and how:

    parse_secret(value)              a Standard Webhooks whsec_ secret, or
                                     ValueError
    sign(keys, message_id, ts, body) the webhook-signature header value
    check_callback_url(url, hosts)   the URL a subscription may deliver to
    Transport.post(url, body, hdrs)  one HTTPS POST to a validated public
                                     address, no redirect followed
    Dispatcher                       a bounded schedule of delivery tasks,
                                     run by a fixed set of worker threads

Delivery follows the Events extension (io.modelcontextprotocol/events) as
ChatGPT receives it: Standard Webhooks HMAC-SHA256 over
"<webhook-id>.<webhook-timestamp>.<body>", the subscription id in
X-MCP-Subscription-Id, one event per POST of at most 256 KiB.

The callback URL is the subscriber's, so it is untrusted: it must be https,
carry no credentials or fragment, and resolve only to globally routable
addresses. The check is made at every connection, not once, and the
connection goes to the address that was checked, with the URL's host name
kept for the Host header, SNI and certificate verification, so a DNS answer
cannot change between the check and the connection. No redirect is followed.
An endpoint's answer is reduced to a category (timeout, http_5xx, ...): no
body, header or status line of it is ever logged or returned to a client.
"""

from __future__ import annotations

import base64
import hashlib
import heapq
import hmac
import http.client
import ipaddress
import itertools
import socket
import ssl
import sys
import threading
import time
from urllib.parse import urlsplit

USER_AGENT = "spear-bridge-events/1"
MAX_BODY = 256 * 1024
MAX_RESPONSE = 64 * 1024
MAX_URL = 2048
TIMEOUT = 5.0

SECRET_PREFIX = "whsec_"
SECRET_MIN, SECRET_MAX = 24, 64

# The categories an endpoint failure is reported as (deliveryStatus.lastError
# and CallbackEndpointError data.reason): nothing of the endpoint's answer.

CONNECTION_REFUSED = "connection_refused"
TIMEOUT_ERROR = "timeout"
TLS_ERROR = "tls_error"
HTTP_4XX = "http_4xx"
HTTP_5XX = "http_5xx"
CHALLENGE_FAILED = "challenge_failed"
CATEGORIES = (CONNECTION_REFUSED, TIMEOUT_ERROR, TLS_ERROR, HTTP_4XX,
              HTTP_5XX, CHALLENGE_FAILED)


class DeliveryError(Exception):
    """One attempt that reached no 2xx: `category` is all that is told."""

    def __init__(self, category, detail=""):
        super().__init__(category)
        self.category = category
        self.detail = detail


def parse_secret(value):
    """The signing key of a whsec_ secret: 24 to 64 bytes, else ValueError."""

    if not isinstance(value, str) or not value.startswith(SECRET_PREFIX):
        raise ValueError("delivery.secret must be a whsec_ secret")

    try:
        key = base64.b64decode(value[len(SECRET_PREFIX):], validate=True)
    except ValueError:
        raise ValueError("delivery.secret is not valid base64") from None

    if not SECRET_MIN <= len(key) <= SECRET_MAX:
        raise ValueError(f"delivery.secret must decode to {SECRET_MIN} to "
                         f"{SECRET_MAX} bytes")

    return key


def sign(keys, message_id, timestamp, body):
    """The webhook-signature value: one v1 signature per key, space-separated,
    so a receiver holding either secret of a rotation verifies it."""

    signed = f"{message_id}.{timestamp}.".encode() + body

    return " ".join(
        "v1," + base64.b64encode(hmac.digest(key, signed, hashlib.sha256)).decode()
        for key in keys)


def signed_headers(keys, message_id, subscription_id, body, now=None):
    """The headers of one attempt: a fresh timestamp, and its signature."""

    timestamp = str(int(time.time() if now is None else now))

    return {"Content-Type": "application/json",
            "webhook-id": message_id,
            "webhook-timestamp": timestamp,
            "webhook-signature": sign(keys, message_id, timestamp, body),
            "X-MCP-Subscription-Id": subscription_id}


def host_allowed(host, hosts):
    """No list allows any host; otherwise the host itself or a subdomain of
    an entry written with a leading dot."""

    if not hosts:
        return True

    host = host.lower().rstrip(".")

    for entry in hosts:
        entry = entry.lower().rstrip(".")

        if host == entry.lstrip(".") or (entry.startswith(".") and host.endswith(entry)):
            return True

    return False


def check_callback_url(url, hosts=()):
    """The split URL a subscription may deliver to, else ValueError."""

    if not isinstance(url, str) or not url or len(url) > MAX_URL:
        raise ValueError("delivery.url must be an absolute https URL")

    try:
        parts = urlsplit(url)
        parts.port
    except ValueError:
        raise ValueError("delivery.url is not a valid URL") from None

    if parts.scheme != "https" or not parts.hostname:
        raise ValueError("delivery.url must be an absolute https URL")

    if parts.username is not None or parts.password is not None or parts.fragment:
        raise ValueError("delivery.url must not carry credentials or a fragment")

    if any(ord(c) < 33 or ord(c) > 126 for c in url):
        raise ValueError("delivery.url must be plain ASCII without spaces")

    if not host_allowed(parts.hostname, hosts):
        raise ValueError("delivery.url host is not one the operator allows")

    return parts


def address_allowed(address, allow_private=False):
    """A globally routable unicast address (IANA special-purpose registries,
    as ipaddress knows them); with allow_private, any but the unspecified
    and multicast ones -- for a test receiver the operator runs."""

    ip = ipaddress.ip_address(address.split("%", 1)[0])

    if isinstance(ip, ipaddress.IPv6Address) and ip.ipv4_mapped is not None:
        ip = ip.ipv4_mapped

    if ip.is_unspecified or ip.is_multicast:
        return False

    return True if allow_private else ip.is_global


class _PinnedHTTPSConnection(http.client.HTTPSConnection):
    """HTTPS to one checked address, the URL's host kept for SNI, the
    certificate check and the Host header."""

    def __init__(self, host, port, address, context, timeout):
        super().__init__(host, port, context=context, timeout=timeout)
        self._address = address

    def connect(self):
        sock = socket.create_connection((self._address, self.port), self.timeout)

        try:
            self.sock = self._context.wrap_socket(sock, server_hostname=self.host)
        except BaseException:
            sock.close()
            raise


class Transport:
    """One POST at a time to a subscriber's endpoint, SSRF-checked at every
    connection. `resolver` and `context` are seams for tests."""

    def __init__(self, allow_private=False, context=None, timeout=TIMEOUT,
                 resolver=socket.getaddrinfo, hosts=()):
        self.allow_private = allow_private
        self.context = context or ssl.create_default_context()
        self.timeout = timeout
        self.resolver = resolver
        self.hosts = tuple(hosts)

    def resolve(self, host, port):
        """The address to connect to: every answer must be allowed, so that a
        mixed answer cannot slip an internal one past the check."""

        try:
            literal = ipaddress.ip_address(host)
        except ValueError:
            literal = None

        if literal is not None:
            addresses = [str(literal)]
        else:
            try:
                infos = self.resolver(host, port, type=socket.SOCK_STREAM)
            except (socket.gaierror, UnicodeError, OSError):
                raise DeliveryError(CONNECTION_REFUSED, "resolve") from None

            addresses = [info[4][0] for info in infos]

        if not addresses:
            raise DeliveryError(CONNECTION_REFUSED, "resolve")

        for address in addresses:
            if not address_allowed(address, self.allow_private):
                raise DeliveryError(CONNECTION_REFUSED, "blocked address")

        return addresses[0]

    def post(self, url, body, headers):
        """(status, body) of a 2xx; DeliveryError for anything else."""

        if len(body) > MAX_BODY:
            raise DeliveryError(HTTP_4XX, "body over 256 KiB")

        try:
            parts = check_callback_url(url, self.hosts)
        except ValueError:
            raise DeliveryError(CONNECTION_REFUSED, "url") from None

        port = parts.port or 443
        address = self.resolve(parts.hostname, port)
        target = (parts.path or "/") + (f"?{parts.query}" if parts.query else "")
        connection = _PinnedHTTPSConnection(parts.hostname, port, address,
                                            self.context, self.timeout)

        try:
            connection.request("POST", target, body=body,
                               headers={**headers, "User-Agent": USER_AGENT})
            response = connection.getresponse()
            status = response.status
            answer = response.read(MAX_RESPONSE)
        except (socket.timeout, TimeoutError):
            raise DeliveryError(TIMEOUT_ERROR) from None
        except (ssl.SSLError, ssl.CertificateError):
            raise DeliveryError(TLS_ERROR) from None
        except (OSError, http.client.HTTPException):
            raise DeliveryError(CONNECTION_REFUSED) from None
        finally:
            connection.close()

        if 200 <= status < 300:
            return status, answer

        # A redirect is not followed: it is the endpoint's failure.

        error = DeliveryError(HTTP_5XX if status >= 500 else HTTP_4XX)
        error.status = status

        raise error


# Each delivery is retried on its own, with these waits before attempts 2..5:
# five attempts within about eleven minutes, never indefinitely.

BACKOFF = (5.0, 30.0, 120.0, 480.0)
MAX_PENDING = 1024
WORKERS = 2


class Dispatcher:
    """A bounded schedule of tasks, run when due by a few worker threads.

    schedule() never blocks: it is called from the thread that observed a
    turn's end, under the session's lock. A full schedule refuses the task,
    and the refusal is counted, never waited on. A task is a callable; one
    that wants another attempt schedules itself again.
    """

    def __init__(self, workers=WORKERS, limit=MAX_PENDING, name="events"):
        self._heap = []
        self._seq = itertools.count()
        self._lock = threading.Condition()
        self._limit = limit
        self._stopping = False
        self._running = 0
        self.dropped = 0
        self.failed = 0
        self._threads = [threading.Thread(target=self._work, daemon=True,
                                          name=f"{name}-{index}")
                         for index in range(workers)]

        for thread in self._threads:
            thread.start()

    def schedule(self, task, delay=0.0):
        with self._lock:
            if self._stopping or len(self._heap) >= self._limit:
                self.dropped += 1

                return False

            heapq.heappush(self._heap, (time.monotonic() + max(0.0, delay),
                                        next(self._seq), task))
            self._lock.notify()

            return True

    def pending(self):
        with self._lock:
            return len(self._heap) + self._running

    def idle(self, timeout=10.0):
        """Wait until nothing is due or running (tests, shutdown)."""

        deadline = time.monotonic() + timeout

        with self._lock:
            while self._heap or self._running:
                due = self._heap[0][0] if self._heap else None

                # Work scheduled for later is not waited on.

                if not self._running and due is not None and due > time.monotonic() + 0.05:
                    return True

                left = deadline - time.monotonic()

                if left <= 0:
                    return False

                self._lock.wait(min(left, 0.05))

        return True

    def close(self, timeout=2.0):
        with self._lock:
            self._stopping = True
            self._heap.clear()
            self._lock.notify_all()

        for thread in self._threads:
            thread.join(timeout)

    def _work(self):
        while True:
            with self._lock:
                while not self._stopping:
                    if self._heap:
                        wait = self._heap[0][0] - time.monotonic()

                        if wait <= 0:
                            break

                        self._lock.wait(min(wait, 1.0))
                    else:
                        self._lock.wait()

                if self._stopping:
                    return

                _, _, task = heapq.heappop(self._heap)
                self._running += 1

            try:
                task()
            except Exception as exc:
                self.failed += 1
                sys.stderr.write(f"[spear-bridge] events task failed: "
                                 f"{type(exc).__name__}\n")
            finally:
                with self._lock:
                    self._running -= 1
                    self._lock.notify_all()
