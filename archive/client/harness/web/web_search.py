# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 heig-vd
"""Native web search for SPEAR's tool layer.

The operator `!web` path and the model-facing `search_internet` handler both
need the same thing: a bounded, validated list of sources from a search
provider, formatted the same way. This module is that provider adapter.

A controller-configured SPEAR_BRAVE_API_KEY selects the official Brave
Search API instead of the keyless DDGS backends. No key is required for
DDGS. A configured API is not retried or silently switched on failure.

What it guarantees, and why each guarantee is here:

  - Explicit backends, bounded attempts. The default `backend="auto"`
    in ddgs picks engines by shuffle and has been observed to return
    unusable relative redirect paths (``/go/v1/...``) that cannot be
    fetched. We name the backends we accept (``yandex``, then
    ``mojeek`` as fallback), at most two attempts, one backend each.

  - No invented URL resolution. ddgs results may carry href values that
    are not absolute URLs. A relative path like ``/go/v1/...`` is a
    provider-internal redirect token; resolving it by guessing a host
    would send the model somewhere the provider never vouched for. Such
    results are dropped, not repaired.

  - Absolute http(s) URLs only. A search result is a source the model
    will read; anything that is not an absolute http/https URL with a
    valid hostname is not one.

  - Distinct failure outcomes. "No results" (the providers answered,
    nothing matched), "provider failure" (every attempt errored), and
    "malformed-only" (results existed but all URLs were unusable) are
    different facts for the caller and the operator, and are reported
    differently.
"""

import logging
import os
import json
import re
from urllib.parse import urlsplit

logger = logging.getLogger(__name__)

#: Backends tried in order, at most MAX_ATTEMPTS calls to the provider.
#: These are the engines confirmed present in the installed ddgs
#: 9.14.4 text category.
SEARCH_BACKENDS = ("yandex", "mojeek")

#: Hard cap on provider attempts for a single search.
MAX_ATTEMPTS = 2

#: Timeout passed to DDGS (seconds); library/transport overhead can add
#: elapsed time beyond this value.
ATTEMPT_TIMEOUT = 10


class SearchProviderError(Exception):
    """Search failed or was incomplete. Distinct from no results."""


class NoUsableSourcesError(SearchProviderError):
    """Results were returned but all URLs were malformed/unusable."""


def _is_absolute_http_url(url):
    """True only for absolute http(s) URLs with a valid hostname.

    Rejects relative redirect tokens (``/go/v1/...``), protocol-relative
    URLs, and anything else whose target would have to be guessed. Uses
    ``urlsplit`` to validate scheme, actual hostname, and detect
    credentials or control characters.
    """

    if not isinstance(url, str):
        return False

    url = url.strip()

    if not url:
        return False

    # Protocol-relative URLs have no scheme in urlsplit.
    if url.startswith("//"):
        return False

    try:
        parsed = urlsplit(url)
        port = parsed.port
    except ValueError:
        return False

    # Check for whitespace or control characters in the raw string.
    if re.search(r"[\s\x00-\x1f\x7f]", url):
        return False

    # Scheme must be http or https (case-insensitive per RFC).
    if parsed.scheme.lower() not in ("http", "https"):
        return False

    # Hostname must exist and not be empty.
    hostname = parsed.hostname
    if not hostname:
        return False

    # Reject URLs with credentials (user:password@host).
    if parsed.username is not None or parsed.password is not None:
        return False

    # Port validation (urlsplit handles invalid ports by raising, but we
    # also check for None which means default port).
    if port is not None and port <= 0:
        return False

    return True


def _clean_result(raw):
    """Normalise one provider result, or return None if unusable.

    Keeps only results with a valid absolute http(s) href; title and
    snippet are optional strings, never invented. `published` is kept
    only when the provider supplies it as a string (Brave's `age` field
    or a DDGS date if present); it is never synthesised, so the model
    can trust its presence but must tolerate its absence.
    """

    if not isinstance(raw, dict):
        return None

    href = raw.get("href") or raw.get("url") or ""

    if not _is_absolute_http_url(href):
        return None

    title = raw.get("title")
    snippet = raw.get("body")

    published = raw.get("published") or raw.get("age") or ""

    result = {
        "title": str(title).strip() if title else "",
        "url": str(href).strip(),
        "snippet": str(snippet).strip() if snippet else "",
    }

    if isinstance(published, str) and published.strip():
        result["published"] = published.strip()

    return result


def _dedupe(results):
    """Collapse results that point at the same absolute URL.

    Deduplication is conservative: exact URL match only. We do not
    lowercase (paths are case-sensitive) or strip trailing slashes
    indiscriminately (some servers treat them as distinct resources).
    """

    seen = set()
    unique = []

    for result in results:
        key = result["url"]

        if key in seen:
            continue

        seen.add(key)
        unique.append(result)

    return unique


def _bound_error_text(exc):
    """Summarise an exception for model-visible error text.

    Only the exception type is exposed: provider messages can carry
    request URLs, tokens or credential fragments, and that payload
    must not be emitted in logs or model-visible text.
    """

    return type(exc).__name__


BRAVE_ENDPOINT = "https://api.search.brave.com/res/v1/web/search"
MAX_RESPONSE_BYTES = 2 * 1024 * 1024


def _brave_api(query, max_results, token):
    """Official search API; controller-side only, no credential in results.

    A configured key explicitly selects this provider. Do not silently send
    the query to other services on failure or retry a rate-limited request.
    """
    import requests

    try:
        with requests.get(
            BRAVE_ENDPOINT,
            params={"q": query, "count": min(max_results, 20),
                    "text_decorations": "false"},
            headers={"Accept": "application/json", "X-Subscription-Token": token},
            timeout=(5, 10), allow_redirects=False, stream=True,
        ) as response:
            if response.status_code != 200:
                raise SearchProviderError(f"Brave Search API: HTTP {response.status_code}")
            data = bytearray()
            for chunk in response.iter_content(chunk_size=16384):
                data.extend(chunk)
                if len(data) > MAX_RESPONSE_BYTES:
                    raise SearchProviderError("Brave Search API: response too large")
            payload = json.loads(data)
    except SearchProviderError:
        raise
    except Exception as exc:
        raise SearchProviderError(
            f"Brave Search API: {type(exc).__name__}") from None

    if not isinstance(payload, dict):
        raise SearchProviderError("Brave Search API: invalid response")
    web = payload.get("web", {})
    if not isinstance(web, dict) or not isinstance(web.get("results", []), list):
        raise SearchProviderError("Brave Search API: invalid results")
    rows = web.get("results", [])
    cleaned = [_clean_result({"href": row.get("url"), "title": row.get("title"),
                              "body": row.get("description"), "age": row.get("age")})
               for row in rows if isinstance(row, dict)]
    usable = _dedupe([row for row in cleaned if row])
    if rows and not usable:
        raise NoUsableSourcesError("Brave Search API: no usable source URLs")
    return usable[:max_results]


def search_web(query, max_results=6):
    """Search the web and return validated, deduplicated results.

    Returns a list of dicts with keys ``title``, ``url``, ``snippet``.

    Raises:
        SearchProviderError: Every bounded attempt failed (network error,
            timeout, etc). The message distinguishes this from "no results".
        NoUsableSourcesError: Results were returned but all URLs were
            malformed or unusable (e.g., only relative redirect tokens).

    The distinction matters: "no results" is an answer, "provider failure"
    or "malformed-only" are not, and callers must not report a failure as
    an absence of information. An empty response combined with a provider failure is incomplete,
    not proof that no results exist.
    """

    if not query or not str(query).strip():
        return []

    query = str(query).strip()
    max_results = min(20, max(1, int(max_results)))
    token = os.environ.get("SPEAR_BRAVE_API_KEY", "").strip()
    if token:
        return _brave_api(query, max_results, token)

    errors = []
    answered = False
    saw_any_raw_results = False

    for backend in SEARCH_BACKENDS[:MAX_ATTEMPTS]:
        try:
            from ddgs import DDGS

            results = list(
                DDGS(timeout=ATTEMPT_TIMEOUT).text(
                    query,
                    backend=backend,
                    max_results=max_results,
                )
            )
        except Exception as exc:  # noqa: BLE001 - provider errors are opaque
            logger.warning("web search backend %s failed: %s", backend, type(exc).__name__)
            errors.append(f"{backend}: {_bound_error_text(exc)}")
            continue

        answered = True

        if results:
            saw_any_raw_results = True

        cleaned = [r for r in (_clean_result(raw) for raw in results) if r]

        if cleaned:
            return _dedupe(cleaned)[:max_results]

        # The backend answered but produced no usable results. Remember
        # that and try the fallback backend before declaring emptiness.
        logger.info("web search backend %s returned no usable results", backend)

    # All attempts exhausted without a usable source.
    if not answered:
        # Every bounded attempt errored: this is provider failure, not
        # an absence of information.
        raise SearchProviderError("; ".join(errors))

    if saw_any_raw_results:
        # A backend answered but every href it returned was unusable.
        # Fold in any co-occurring attempt errors for context.
        if errors:
            raise NoUsableSourcesError(
                "returned only malformed URLs; other attempts also failed: "
                + "; ".join(errors)
            )

        raise NoUsableSourcesError("returned only malformed or unusable URLs")

    if errors:
        raise SearchProviderError("incomplete search; no usable results; " + "; ".join(errors))
    return []


def format_results(results):
    """Format results the way the tool handler and `!web` display expect.

    Layout is contract: `show_web_sources` parses the numbered lines and
    the URL lines to render the source list, so the shape below must not
    drift without updating that renderer.

    Keep the URL on its own line, and show the provider's date/age as
    unverified metadata on a separate line when present.
    """

    out = []

    for i, r in enumerate(results, 1):
        published = f"\n    Provider date/age: {r['published']}" if r.get("published") else ""
        out.append(
            f"[{i}] {r['title']}\n"
            f"    {r['url']}{published}\n"
            f"    {r['snippet']}"
        )

    return "\n\n".join(out)
