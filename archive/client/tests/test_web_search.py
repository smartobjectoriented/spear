# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 heig-vd
"""Tests for the web search provider adapter.

Focused on the failure this adapter exists to prevent: a provider that
returns relative redirect tokens instead of absolute URLs, or that
errors out entirely. No live network calls are made.
"""

import sys
import os
import json
import types
import unittest
from unittest import mock

sys.path.insert(0, str(__import__("pathlib").Path(__file__).resolve().parents[1]))

from harness.web import web_search as ws


class FakeDDGS:
    """Stand-in for ddgs.DDGS returning canned results per call."""

    def __init__(self, responses):
        # responses: list of (backend, results_or_exception) in call order.
        self.responses = list(responses)
        self.calls = []

    def text(self, query, **kwargs):
        self.calls.append((query, kwargs))

        if not self.responses:
            raise AssertionError("more attempts than canned responses")

        backend, outcome = self.responses.pop(0)
        assert kwargs.get("backend") == backend, (
            f"attempt used backend {kwargs.get('backend')!r}, expected {backend!r}"
        )

        if isinstance(outcome, Exception):
            raise outcome

        return outcome


def _patch_ddgs(fake):
    module = types.ModuleType("ddgs")
    module.DDGS = lambda *a, **k: fake

    return mock.patch.dict(sys.modules, {"ddgs": module})


class TestUrlValidation(unittest.TestCase):
    def test_rejects_relative_redirect_paths(self):
        raw = {
            "href": "/go/v1/abc123?rut=xyz",
            "title": "Redirect token",
            "body": "no absolute target",
        }

        self.assertIsNone(ws._clean_result(raw))

    def test_rejects_non_http_and_hostless_urls(self):
        for url in ("ftp://example.com/x", "http://", "https:///path",
                    "//cdn.example.com/x", "", None):
            raw = {"href": url, "title": "t", "body": "b"}

            self.assertIsNone(ws._clean_result(raw), msg=f"accepted {url!r}")

    def test_rejects_malformed_hostnames(self):
        for url in ("http:///path", "https://", "http://:8080/x",
                    "https://example.com:abc/x", "https://example.com:99999/x",
                    "https://@example.com/x",
                    "http:// user@host/x", "https://exa mple.com/x",
                    "http://host\x00evil.com/"):
            raw = {"href": url, "title": "t", "body": "b"}

            self.assertIsNone(ws._clean_result(raw), msg=f"accepted {url!r}")

    def test_rejects_urls_with_credentials(self):
        raw = {"href": "https://user:pass@example.com/x", "title": "t", "body": "b"}

        self.assertIsNone(ws._clean_result(raw))

    def test_rejects_whitespace_in_url(self):
        for url in ("https://example.com/a b", "https://exa mple.com/x"):
            raw = {"href": url, "title": "t", "body": "b"}

            self.assertIsNone(ws._clean_result(raw), msg=f"accepted {url!r}")

    def test_accepts_absolute_http_urls(self):
        raw = {"href": "https://example.com/page", "title": "T", "body": "B"}
        result = ws._clean_result(raw)

        self.assertIsNotNone(result)
        self.assertEqual(result["url"], "https://example.com/page")

    def test_accepts_url_with_explicit_port(self):
        raw = {"href": "https://example.com:8443/page", "title": "T", "body": "B"}

        self.assertIsNotNone(ws._clean_result(raw))


@mock.patch.dict(os.environ, {"SPEAR_BRAVE_API_KEY": ""})
class TestSearchWeb(unittest.TestCase):
    def test_deduplicates_exact_url_only(self):
        # Exact duplicates collapse; case-different and trailing-slash
        # variants are DISTINCT resources and must survive.
        fake = FakeDDGS([("yandex", [
            {"href": "https://a.example/p", "title": "1", "body": "b1"},
            {"href": "https://a.example/p", "title": "1 exact dup", "body": "b1"},
            {"href": "https://a.example/P", "title": "2 case diff", "body": "b2"},
            {"href": "https://a.example/p/", "title": "3 trailing slash", "body": "b3"},
        ])])

        with _patch_ddgs(fake):
            results = ws.search_web("query", max_results=6)

        self.assertEqual(len(results), 3)
        self.assertEqual(
            [r["url"] for r in results],
            ["https://a.example/p", "https://a.example/P", "https://a.example/p/"],
        )

    def test_falls_back_when_first_backend_returns_only_relative_urls(self):
        fake = FakeDDGS([
            ("yandex", [
                {"href": "/go/v1/token", "title": "rel", "body": "b"},
            ]),
            ("mojeek", [
                {"href": "https://ok.example/r", "title": "OK", "body": "b"},
            ]),
        ])

        with _patch_ddgs(fake):
            results = ws.search_web("query", max_results=6)

        self.assertEqual(len(fake.calls), 2)
        self.assertEqual(results[0]["url"], "https://ok.example/r")

    def test_bounded_attempts_never_exceed_two(self):
        fake = FakeDDGS([
            ("yandex", RuntimeError("rate limited")),
            ("mojeek", RuntimeError("timeout")),
        ])

        with _patch_ddgs(fake):
            with self.assertRaises(ws.SearchProviderError):
                ws.search_web("query", max_results=6)

        self.assertEqual(len(fake.calls), 2)
        # A third backend would be a third attempt; the list is capped.
        self.assertEqual(len(ws.SEARCH_BACKENDS), ws.MAX_ATTEMPTS)

    def test_all_backends_error_raises_provider_error(self):
        fake = FakeDDGS([
            ("yandex", RuntimeError("boom")),
            ("mojeek", RuntimeError("boom too")),
        ])

        with _patch_ddgs(fake):
            with self.assertRaises(ws.SearchProviderError) as ctx:
                ws.search_web("query")

        self.assertIn("yandex", str(ctx.exception))
        self.assertIn("mojeek", str(ctx.exception))

    def test_no_results_when_providers_answer_but_yield_nothing(self):
        fake = FakeDDGS([
            ("yandex", []),
            ("mojeek", []),
        ])

        with _patch_ddgs(fake):
            results = ws.search_web("query")

        self.assertEqual(results, [])

    def test_malformed_only_results_raise_not_empty(self):
        # Every backend answered, but only with unusable relative tokens:
        # this is a quality failure, not "no results".
        fake = FakeDDGS([
            ("yandex", [{"href": "/go/v1/token", "title": "rel", "body": "b"}]),
            ("mojeek", [{"href": "/go/v1/other", "title": "rel", "body": "b"}]),
        ])

        with _patch_ddgs(fake):
            with self.assertRaises(ws.NoUsableSourcesError):
                ws.search_web("query")

    def test_mixed_failure_and_empty_is_incomplete(self):
        # One backend errored, the other answered cleanly with nothing:
        # this is an incomplete search, not proof of absence.
        fake = FakeDDGS([
            ("yandex", RuntimeError("boom")),
            ("mojeek", []),
        ])

        with _patch_ddgs(fake):
            with self.assertRaisesRegex(ws.SearchProviderError, "incomplete search"):
                ws.search_web("query")

    def test_mixed_malformed_and_error_raises_with_error_context(self):
        fake = FakeDDGS([
            ("yandex", [{"href": "/go/v1/token", "title": "rel", "body": "b"}]),
            ("mojeek", RuntimeError("boom")),
        ])

        with _patch_ddgs(fake):
            with self.assertRaises(ws.NoUsableSourcesError) as ctx:
                ws.search_web("query")

        self.assertIn("mojeek", str(ctx.exception))

    def test_error_text_exposes_no_provider_payload(self):
        # Provider messages can carry request URLs or credential
        # fragments; only the exception type may reach the caller.
        fake = FakeDDGS([
            ("yandex", RuntimeError("api_key=SECRET123 https://internal/?tok=abc")),
            ("mojeek", RuntimeError("boom")),
        ])

        with _patch_ddgs(fake):
            with self.assertRaises(ws.SearchProviderError) as ctx:
                ws.search_web("query")

        text = str(ctx.exception)
        self.assertNotIn("SECRET123", text)
        self.assertNotIn("tok=abc", text)
        self.assertIn("RuntimeError", text)

    def test_empty_query_short_circuits(self):
        fake = FakeDDGS([])

        with _patch_ddgs(fake):
            self.assertEqual(ws.search_web(""), [])
            self.assertEqual(ws.search_web("   "), [])

        self.assertEqual(fake.calls, [])


class TestBraveApi(unittest.TestCase):
    def response(self, payload, status=200):
        response = mock.MagicMock()
        response.__enter__.return_value = response
        response.status_code = status
        response.iter_content.return_value = [json.dumps(payload).encode()]
        return response

    @mock.patch.dict(os.environ, {"SPEAR_BRAVE_API_KEY": "test-only"})
    def test_configured_api_returns_sources_without_ddgs(self):
        payload = {"web": {"results": [
            {"title": "EVL", "url": "https://example.org/evl", "description": "doc"},
            {"title": "bad", "url": "/go/v1/opaque", "description": "bad"}]}}
        with mock.patch("requests.get", return_value=self.response(payload)) as get:
            rows = ws.search_web("EVL")
        self.assertEqual(rows, [{"title": "EVL", "url": "https://example.org/evl",
                                 "snippet": "doc"}])
        self.assertEqual(get.call_args.args[0], ws.BRAVE_ENDPOINT)
        self.assertFalse(get.call_args.kwargs["allow_redirects"])
        self.assertEqual(get.call_args.kwargs["headers"]["X-Subscription-Token"], "test-only")

    @mock.patch.dict(os.environ, {"SPEAR_BRAVE_API_KEY": "test-only"})
    def test_rate_limit_is_reported_without_retry_or_secret(self):
        with mock.patch("requests.get", return_value=self.response({}, 429)) as get:
            with self.assertRaisesRegex(ws.SearchProviderError, "HTTP 429"):
                ws.search_web("EVL")
        self.assertEqual(get.call_count, 1)

    @mock.patch.dict(os.environ, {"SPEAR_BRAVE_API_KEY": "test-only"})
    def test_transport_failure_sanitized(self):
        with mock.patch("requests.get", side_effect=RuntimeError("test-only")):
            with self.assertRaises(ws.SearchProviderError) as exc:
                ws.search_web("EVL")
        self.assertNotIn("test-only", str(exc.exception))


class TestFormatResults(unittest.TestCase):
    def test_layout_matches_show_web_sources_contract(self):
        results = [
            {"title": "First", "url": "https://a.example/1", "snippet": "s1"},
            {"title": "Second", "url": "https://b.example/2", "snippet": "s2"},
        ]

        text = ws.format_results(results)

        self.assertTrue(text.startswith("[1] First\n    https://a.example/1\n    s1"))
        self.assertIn("[2] Second", text)

    def test_provider_date_preserves_bare_url(self):
        results = [
            {"title": "Dated", "url": "https://a.example/1",
             "snippet": "s1", "published": "2026-04-01"},
            {"title": "Undated", "url": "https://b.example/2", "snippet": "s2"},
        ]

        text = ws.format_results(results)

        self.assertIn("https://a.example/1\n    Provider date/age: 2026-04-01", text)
        # Undated results must not gain an empty marker.
        self.assertIn("    https://b.example/2\n", text)


if __name__ == "__main__":
    unittest.main()
