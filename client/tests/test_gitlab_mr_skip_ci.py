# SPDX-License-Identifier: GPL-2.0
"""Explicit operator CI exception: mocked transport only."""
import json
import unittest
from unittest.mock import patch
from harness.gitlab_mr import GitLabMRBlocked, GitLabMRError, GitLabMRDenied, Mode
from tests.test_gitlab_mr import client, reply, mr_payload, HEAD_SHA, MERGED_SHA, TOKEN

def project(value):
    return reply(200, {"id": 42, "only_allow_merge_if_pipeline_succeeds": value})

def pending(**kw):
    data = dict(detailed_merge_status="ci_still_running",
                head_pipeline={"id": 1, "sha": HEAD_SHA, "status": "pending"})
    data.update(kw)
    return reply(200, mr_payload(**data))

def ready():
    return pending(detailed_merge_status="mergeable")

def merged():
    return reply(200, mr_payload(state="merged", detailed_merge_status="merged",
                                 merged_commit_sha=MERGED_SHA))

class SkipCI(unittest.TestCase):
    def skip(self, api):
        return api.merge_skip_ci(27, HEAD_SHA, mode=Mode.AUTO, capability=True)

    def test_checks_read_only(self):
        api,t=client(pending(user={"can_merge":True},has_conflicts=False),project(True))
        result=api.checks(27)
        self.assertTrue(result["ci_required"])
        self.assertTrue(result["can_merge"])
        self.assertFalse(result["has_conflicts"])
        self.assertEqual(t.methods(),["GET","GET"])

    def test_cancel_exact_pending_pipeline_then_merge(self):
        first = pending(has_conflicts=False, blocking_discussions_resolved=True,
                        user={"can_merge":True})
        api,t=client(first,project(False),reply(200),ready(),reply(200),merged())
        result=api.merge_skip_ci(27,HEAD_SHA,mode=Mode.AUTO,capability=True,
                                 cancel_pending_pipeline_id=1)
        self.assertTrue(result["merged"])
        self.assertEqual(t.methods(),["GET","GET","POST","GET","PUT","GET"])
        self.assertTrue(t.calls[2][1].endswith("/pipelines/1/cancel"))

    def test_cancel_wrong_id_or_running_or_ci_required_refused(self):
        for first, setting, pid in (
            (pending(has_conflicts=False,blocking_discussions_resolved=True,
                     user={"can_merge":True}),False,2),
            (pending(has_conflicts=False,blocking_discussions_resolved=True,
                     user={"can_merge":True},
                     head_pipeline={"id":1,"sha":HEAD_SHA,"status":"running"}),False,1),
            (pending(has_conflicts=False,blocking_discussions_resolved=True,
                     user={"can_merge":True}),True,1)):
            api,t=client(first,project(setting))
            with self.assertRaises(GitLabMRBlocked):
                api.merge_skip_ci(27,HEAD_SHA,mode=Mode.AUTO,capability=True,
                                  cancel_pending_pipeline_id=pid)
            self.assertEqual(t.methods(),["GET","GET"])

    def test_success_restore(self):
        api,t = client(pending(), project(True), reply(200), project(False),
                       ready(), reply(200), merged(), reply(200), project(True))
        result = self.skip(api)
        self.assertTrue(result["merged"])
        self.assertTrue(result["ci_setting_restored"])
        puts = [(u,json.loads(b)) for m,u,h,b in t.calls if m=="PUT"]
        self.assertEqual([b for u,b in puts], [
            {"only_allow_merge_if_pipeline_succeeds":False},
            {"sha":HEAD_SHA,"auto_merge":False},
            {"only_allow_merge_if_pipeline_succeeds":True}])
        self.assertEqual(puts[0][0], puts[2][0])
        self.assertTrue(puts[1][0].endswith("/merge_requests/27/merge"))

    def test_ordinary_still_blocks(self):
        api,t = client(pending())
        with self.assertRaises(GitLabMRBlocked):
            api.merge(27, HEAD_SHA, mode=Mode.AUTO, capability=True)
        self.assertEqual(t.methods(), ["GET"])

    def test_initial_non_ci_blockers(self):
        for changes in ({"draft":True},{"sha":"f"*40},
                        {"detailed_merge_status":"not_approved"},
                        {"detailed_merge_status":"conflict"},
                        {"target_branch":"other"},
                        {"source_project_id":43},
                        {"head_pipeline":{"sha":"f"*40,"status":"pending"}}):
            with self.subTest(changes=changes):
                api,t=client(pending(**changes))
                with self.assertRaises(GitLabMRBlocked):
                    self.skip(api)
                self.assertEqual(t.methods(),["GET"])

    def test_ambiguous_disable_restores(self):
        api,t=client(pending(),project(True),GitLabMRError("network failure"),
                     reply(200),project(True))
        with self.assertRaisesRegex(GitLabMRError,"network failure"):
            self.skip(api)
        self.assertEqual(t.methods(),["GET","GET","PUT","PUT","GET"])
        self.assertEqual(json.loads(t.calls[3][3]),{"only_allow_merge_if_pipeline_succeeds":True})

    def test_disable_verification_failure_restores(self):
        api,t=client(pending(),project(True),reply(200),GitLabMRError("network failure"),
                     reply(200),project(True))
        with self.assertRaises(GitLabMRError):
            self.skip(api)
        self.assertEqual(t.methods(),["GET","GET","PUT","GET","PUT","GET"])

    def test_merge_failure_restores(self):
        api,t=client(pending(),project(True),reply(200),project(False),
                     ready(),reply(405),reply(200),project(True))
        with self.assertRaises(GitLabMRBlocked):
            self.skip(api)
        self.assertEqual(json.loads(t.calls[-2][3]),{"only_allow_merge_if_pipeline_succeeds":True})

    def test_restore_failure_loud_and_state_known(self):
        api,t=client(pending(),project(True),reply(200),project(False),
                     ready(),reply(200),merged(),reply(403))
        with self.assertRaisesRegex(GitLabMRError,"CRITICAL.*MR state=merged") as exc:
            self.skip(api)
        self.assertNotIn(TOKEN,str(exc.exception))

    def test_original_false_no_project_mutation(self):
        api,t=client(pending(),project(False),ready(),reply(200),merged())
        self.assertFalse(self.skip(api)["ci_setting_restored"])
        self.assertEqual(t.methods(),["GET","GET","GET","PUT","GET"])
        self.assertTrue(t.calls[3][1].endswith("/merge_requests/27/merge"))

    def test_already_mergeable_no_project_mutation(self):
        api,t=client(ready(),project(True),ready(),reply(200),merged())
        self.assertFalse(self.skip(api)["ci_setting_restored"])
        self.assertEqual(t.methods(),["GET","GET","GET","PUT","GET"])

    def test_other_blocker_after_disable_restores(self):
        api,t=client(pending(),project(True),reply(200),project(False),
                     pending(detailed_merge_status="not_approved"),reply(200),project(True))
        with self.assertRaises(GitLabMRBlocked):
            self.skip(api)
        self.assertEqual(t.methods(),["GET","GET","PUT","GET","GET","PUT","GET"])

    def test_original_false_still_ci_blocked_server_decides(self):
        api,t=client(pending(),project(False),*[pending() for _ in range(6)],
                     project(False),reply(405))
        with patch("time.sleep"):
            with self.assertRaises(GitLabMRBlocked):
                self.skip(api)
        self.assertEqual(t.methods().count("PUT"),1)
        self.assertTrue(t.calls[-1][1].endswith("/merge_requests/27/merge"))
        self.assertEqual(json.loads(t.calls[-1][3]),{"sha":HEAD_SHA,"auto_merge":False})

    def test_relaxed_ci_only_server_accepts(self):
        api,t=client(pending(),project(True),reply(200),project(False),
                     *[pending() for _ in range(6)],project(False),
                     reply(200),merged(),reply(200),project(True))
        with patch("time.sleep"):
            self.assertTrue(self.skip(api)["merged"])
        self.assertEqual(t.methods().count("PUT"),3)

    def test_ci_only_with_conflict_does_not_merge(self):
        api,t=client(pending(),project(False),
                     *[pending(has_conflicts=True) for _ in range(6)],project(False))
        with patch("time.sleep"):
            with self.assertRaises(GitLabMRBlocked):
                self.skip(api)
        self.assertNotIn("PUT",t.methods())

    def test_safe_denied(self):
        api,t=client()
        with self.assertRaises(GitLabMRDenied):
            api.merge_skip_ci(27,HEAD_SHA)
        self.assertEqual(t.calls,[])

if __name__ == "__main__":
    unittest.main()
