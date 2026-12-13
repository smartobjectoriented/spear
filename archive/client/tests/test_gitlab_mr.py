# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 heig-vd
"""Unit tests for the GitLab MR adapter (harness.gitlab_mr).

Transport is mocked; no test touches the network or real credentials.
"""

import json
import os
import tempfile
import unittest

from harness import gitlab_mr
from harness.gitlab_mr import (
    GitLabMRClient,
    GitLabMRAuthError,
    GitLabMRBlocked,
    GitLabMRConfigError,
    GitLabMRDenied,
    GitLabMRError,
    Mode,
    TransportReply,
    UrllibTransport,
)

PROJECT = "mecatronyx/opencnc/opencn-ng"
BASE = "https://gitlab.com/api/v4"
TOKEN = "s3cr3t-token-value"
HEAD_SHA = "190f78bd99" + "0" * 30
MERGED_SHA = "e6e2793240" + "0" * 30
WEB_URL = "https://gitlab.com/mecatronyx/opencnc/opencn-ng/-/merge_requests/27"


def mr_payload(**overrides):
    payload = {
        "iid": 27,
        "project_id": 42,
        "target_project_id": 42,
        "source_project_id": 42,
        "references": {"full": f"{PROJECT}!27"},
        "state": "opened",
        "title": "adapter: GitLab MR status and merge",
        "source_branch": "feature/mr-adapter",
        "target_branch": "main",
        "sha": HEAD_SHA,
        "detailed_merge_status": "can_be_merged",
        "head_pipeline": {"id": 1, "sha": HEAD_SHA, "status": "success"},
        "merged_commit_sha": None,
        "web_url": WEB_URL,
    }
    payload.update(overrides)
    return payload


def reply(status, payload=None):
    body = b"" if payload is None else json.dumps(payload).encode("utf-8")
    return TransportReply(status, body)


class FakeTransport:
    def __init__(self, *replies):
        self._replies = list(replies)
        self.calls = []

    def request(self, method, url, *, headers, body=None, timeout=None):
        self.calls.append((method, url, dict(headers), body))

        if not self._replies:
            raise AssertionError(
                f"unexpected request: {method} {url}"
            )

        item = self._replies.pop(0)

        if isinstance(item, Exception):
            raise item

        return item

    def urls(self):
        return [call[1] for call in self.calls]

    def methods(self):
        return [call[0] for call in self.calls]


def client(*replies, project=PROJECT, token=TOKEN, base_url=BASE):
    transport = FakeTransport(*replies)
    return GitLabMRClient(
        project=project, token=token, base_url=base_url, transport=transport
    ), transport


def merge_ok_client(**mr_overrides):
    merged = mr_payload(
        state="merged",
        detailed_merge_status="merged",
        merged_commit_sha=MERGED_SHA,
        **mr_overrides,
    )
    return client(
        reply(200, mr_payload(**mr_overrides)),
        reply(200, {}),
        reply(200, merged),
    )


class StatusTests(unittest.TestCase):
    def test_status_returns_sanitized_view(self):
        api, transport = client(reply(200, mr_payload()))
        view = api.status(27)

        self.assertEqual(view["iid"], 27)
        self.assertEqual(view["state"], "opened")
        self.assertEqual(view["source_branch"], "feature/mr-adapter")
        self.assertEqual(view["target_branch"], "main")
        self.assertEqual(view["sha"], HEAD_SHA)
        self.assertEqual(view["detailed_merge_status"], "can_be_merged")
        self.assertEqual(view["pipeline_status"], "success")
        self.assertEqual(view["pipeline_sha"], HEAD_SHA)
        self.assertEqual(view["web_url"], WEB_URL)
        self.assertIsNone(view["merged_commit_sha"])
        self.assertEqual(transport.urls(), [
            f"{BASE}/projects/mecatronyx%2Fopencnc%2Fopencn-ng"
            f"/merge_requests/27"
        ])

    def test_status_no_network_denied(self):
        api, transport = client()
        with self.assertRaises(GitLabMRDenied):
            api.status(27, no_network=True)

        self.assertEqual(transport.calls, [])

    def test_status_rejects_bad_iid(self):
        for bad in (0, -1, "27", 2.5, True, None):
            api, transport = client()
            with self.assertRaises(ValueError):
                api.status(bad)

            self.assertEqual(transport.calls, [])

    def test_status_drops_unsafe_web_url(self):
        for bad_url in (
            "http://gitlab.com/x",
            "https://gitlab.com.evil.example/x",
            "https://evil.example/x",
        ):
            api, _ = client(reply(200, mr_payload(web_url=bad_url)))
            self.assertIsNone(api.status(27)["web_url"])

    def test_status_auth_error_is_sanitized(self):
        api, _ = client(reply(401))
        with self.assertRaises(GitLabMRAuthError) as caught:
            api.status(27)

        self.assertNotIn(TOKEN, str(caught.exception))
        self.assertNotIn("body", str(caught.exception).lower())

    def test_status_404_is_blocked(self):
        api, _ = client(reply(404))
        with self.assertRaises(GitLabMRBlocked):
            api.status(27)


class MergeAuthorizationTests(unittest.TestCase):
    def test_safe_mode_denies(self):
        api, transport = client()
        with self.assertRaises(GitLabMRDenied):
            api.merge(27, HEAD_SHA)

        self.assertEqual(transport.calls, [])

    def test_ask_without_confirmation_denies(self):
        api, transport = client()
        with self.assertRaises(GitLabMRDenied):
            api.merge(27, HEAD_SHA, mode=Mode.ASK)

        self.assertEqual(transport.calls, [])

    def test_auto_without_capability_denies(self):
        api, transport = client()
        with self.assertRaises(GitLabMRDenied):
            api.merge(27, HEAD_SHA, mode=Mode.AUTO)

        self.assertEqual(transport.calls, [])

    def test_no_network_denies_even_ask_with_confirmation(self):
        api, transport = client()
        with self.assertRaises(GitLabMRDenied):
            api.merge(27, HEAD_SHA, mode=Mode.ASK,
                      operator_confirmed=True, no_network=True)

        self.assertEqual(transport.calls, [])

    def test_unknown_mode_denies(self):
        api, transport = client()
        with self.assertRaises(GitLabMRDenied):
            api.merge(27, HEAD_SHA, mode="yolo")

        self.assertEqual(transport.calls, [])

    def test_bad_iid_or_sha_never_touches_transport(self):
        api, transport = client()
        with self.assertRaises(ValueError):
            api.merge(0, HEAD_SHA, mode=Mode.AUTO, capability=True)
        with self.assertRaises(ValueError):
            api.merge(27, "190f78", mode=Mode.AUTO, capability=True)

        self.assertEqual(transport.calls, [])


class MergePreconditionTests(unittest.TestCase):
    def assert_blocked(self, mr_overrides, expected=HEAD_SHA, needle=None):
        api, transport = client(reply(200, mr_payload(**mr_overrides)))
        with self.assertRaises(GitLabMRBlocked) as caught:
            api.merge(27, expected, mode=Mode.AUTO, capability=True)

        # Only the re-read GET happened; nothing mutated, nothing retried.
        self.assertEqual(transport.methods(), ["GET"])

        if needle is not None:
            self.assertIn(needle, str(caught.exception))

        self.assertNotIn(TOKEN, str(caught.exception))
        return caught.exception

    def test_stale_sha_blocks(self):
        self.assert_blocked({}, expected="a" * 40, needle="expected SHA")

    def test_pending_pipeline_blocks(self):
        self.assert_blocked(
            {"head_pipeline": {"sha": HEAD_SHA, "status": "running"},
             "detailed_merge_status": "ci_still_running"},
            needle="not successful",
        )

    def test_failed_pipeline_blocks(self):
        self.assert_blocked(
            {"head_pipeline": {"sha": HEAD_SHA, "status": "failed"},
             "detailed_merge_status": "ci_still_running"},
            needle="not successful",
        )

    def test_missing_pipeline_blocks(self):
        self.assert_blocked({"head_pipeline": None}, needle="no pipeline")

    def test_pipeline_for_other_sha_blocks(self):
        self.assert_blocked(
            {"head_pipeline": {"sha": "b" * 40, "status": "success"}},
            needle="pipeline does not belong",
        )

    def test_not_mergeable_status_blocks(self):
        self.assert_blocked(
            {"detailed_merge_status": "conflict"},
            needle="not mergeable",
        )

    def test_wrong_target_branch_blocks(self):
        self.assert_blocked({"target_branch": "develop"},
                            needle="target branch is not main")

    def test_wrong_source_branch_blocks(self):
        self.assert_blocked({"source_branch": "chore/cleanup"},
                            needle="feature/fix/feat")

    def test_fix_and_feat_branches_are_allowed(self):
        for branch in ("fix/thing", "feat/thing", "feature/thing"):
            api, transport = merge_ok_client(source_branch=branch)
            result = api.merge(27, HEAD_SHA, mode=Mode.AUTO, capability=True)
            self.assertTrue(result["merged"])
            self.assertEqual(len(transport.calls), 3)

    def test_draft_title_blocks(self):
        self.assert_blocked({"title": "Draft: wip"}, needle="draft")

    def test_draft_flag_blocks(self):
        self.assert_blocked({"draft": True}, needle="draft")

    def test_wip_title_blocks(self):
        self.assert_blocked({"title": "WIP: wip"}, needle="draft")

    def test_closed_state_blocks(self):
        self.assert_blocked({"state": "closed"}, needle="not open")

    def test_already_merged_state_blocks(self):
        self.assert_blocked({"state": "merged"}, needle="not open")

    def test_wrong_target_project_blocks(self):
        self.assert_blocked({"target_project_id": 99},
                            needle="configured project")

    def test_fork_source_project_blocks(self):
        self.assert_blocked({"source_project_id": 99},
                            needle="different project")

    def test_wrong_reference_blocks(self):
        self.assert_blocked(
            {"references": {"full": "someone/else!27"}},
            needle="reference does not match",
        )


class MergeExecutionTests(unittest.TestCase):
    def test_merge_success_sends_sha_precondition_and_re_reads(self):
        api, transport = merge_ok_client()
        result = api.merge(27, HEAD_SHA, mode=Mode.ASK,
                           operator_confirmed=True)

        self.assertEqual(transport.methods(), ["GET", "PUT", "GET"])
        self.assertEqual(transport.calls[1][1],
                         f"{BASE}/projects/mecatronyx%2Fopencnc%2Fopencn-ng"
                         f"/merge_requests/27/merge")
        self.assertEqual(json.loads(transport.calls[1][3]), {"sha": HEAD_SHA})
        self.assertTrue(result["merged"])
        self.assertFalse(result["pending"])
        self.assertEqual(result["merged_commit_sha"], MERGED_SHA)
        self.assertEqual(result["state"], "merged")

    def test_merge_accepted_but_not_merged_reports_pending(self):
        # The PUT is accepted (HTTP 200) but the re-read still shows the
        # merge request open; the result must not claim a merge.
        still_open = mr_payload()
        api, transport = client(
            reply(200, mr_payload()),
            reply(200, {}),
            reply(200, still_open),
        )
        result = api.merge(27, HEAD_SHA, mode=Mode.AUTO, capability=True)

        self.assertTrue(result["accepted"])
        self.assertFalse(result["merged"])
        self.assertTrue(result["pending"])
        self.assertIsNone(result["merged_commit_sha"])
        self.assertIn("not merged yet", result["message"])

    def test_merge_refused_by_api_is_blocked(self):
        api, _ = client(reply(200, mr_payload()), reply(409))
        with self.assertRaises(GitLabMRBlocked):
            api.merge(27, HEAD_SHA, mode=Mode.AUTO, capability=True)

    def test_merge_auth_error_is_sanitized(self):
        api, _ = client(reply(200, mr_payload()), reply(401))
        with self.assertRaises(GitLabMRAuthError) as caught:
            api.merge(27, HEAD_SHA, mode=Mode.AUTO, capability=True)

        self.assertNotIn(TOKEN, str(caught.exception))

    def test_merge_never_retries_mutation(self):
        api, transport = client(reply(200, mr_payload()), reply(422))
        with self.assertRaises(GitLabMRBlocked):
            api.merge(27, HEAD_SHA, mode=Mode.AUTO, capability=True)

        self.assertEqual(transport.methods(), ["GET", "PUT"])


class TokenSafetyTests(unittest.TestCase):
    def test_token_never_appears_outside_the_header(self):
        api, transport = merge_ok_client()
        result = api.merge(27, HEAD_SHA, mode=Mode.AUTO, capability=True)
        blob = json.dumps(result) + " ".join(transport.urls())
        blob += " ".join(str(call[3]) for call in transport.calls)

        self.assertNotIn(TOKEN, blob)

        for _, _, headers, _ in transport.calls:
            self.assertEqual(headers.get("PRIVATE-TOKEN"), TOKEN)

    def test_token_never_in_error_messages(self):
        api, _ = client(reply(403))
        with self.assertRaises(GitLabMRAuthError) as caught:
            api.status(27)

        self.assertNotIn(TOKEN, str(caught.exception))
        self.assertIsNone(caught.exception.__cause__)


class ConfigurationTests(unittest.TestCase):
    def test_from_env_requires_project(self):
        with self.assertRaises(GitLabMRConfigError):
            GitLabMRClient.from_env(env={"SPEAR_GITLAB_TOKEN": TOKEN})

    def test_from_env_requires_token(self):
        env = {"SPEAR_GITLAB_PROJECT": PROJECT}
        with self.assertRaises(GitLabMRConfigError):
            GitLabMRClient.from_env(env=env)

    def test_from_env_reads_token_file(self):
        with tempfile.NamedTemporaryFile("w", suffix=".token",
                                         delete=False) as handle:
            handle.write(TOKEN + "\n")
            path = handle.name

        try:
            api = GitLabMRClient.from_env(env={
                "SPEAR_GITLAB_PROJECT": PROJECT,
                "SPEAR_GITLAB_TOKEN_FILE": path,
            })
            self.assertEqual(api._token, TOKEN)
        finally:
            os.unlink(path)

    def test_explicit_token_wins_over_file(self):
        with tempfile.NamedTemporaryFile("w", suffix=".token",
                                         delete=False) as handle:
            handle.write("other-token\n")
            path = handle.name

        try:
            api = GitLabMRClient.from_env(env={
                "SPEAR_GITLAB_PROJECT": PROJECT,
                "SPEAR_GITLAB_TOKEN": TOKEN,
                "SPEAR_GITLAB_TOKEN_FILE": path,
            })
            self.assertEqual(api._token, TOKEN)
        finally:
            os.unlink(path)

    def test_missing_token_file_is_config_error(self):
        with self.assertRaises(GitLabMRConfigError):
            GitLabMRClient.from_env(env={
                "SPEAR_GITLAB_PROJECT": PROJECT,
                "SPEAR_GITLAB_TOKEN_FILE": "/nonexistent/spear-token",
            })

    def test_plain_http_base_rejected(self):
        with self.assertRaises(GitLabMRConfigError):
            GitLabMRClient(project=PROJECT, token=TOKEN,
                           base_url="http://gitlab.com/api/v4")

    def test_base_with_query_rejected(self):
        with self.assertRaises(GitLabMRConfigError):
            GitLabMRClient(project=PROJECT, token=TOKEN,
                           base_url=BASE + "?x=1")

    def test_project_path_injection_rejected(self):
        for bad in ("../etc", "a/b/../../c", "a b/c", "-x/y", "a/"):
            with self.assertRaises(GitLabMRConfigError):
                GitLabMRClient(project=bad, token=TOKEN)


class TransportTests(unittest.TestCase):
    def test_urllib_transport_refuses_plain_http_without_network(self):
        transport = UrllibTransport()
        with self.assertRaises(GitLabMRError):
            transport.request("GET", "http://gitlab.com/api/v4/projects",
                              headers={})


if __name__ == "__main__":
    unittest.main()
