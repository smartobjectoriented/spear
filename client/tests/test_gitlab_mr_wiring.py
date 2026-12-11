# SPDX-License-Identifier: GPL-2.0
# Copyright (C) 2026 heig-vd
"""Wiring tests for the GitLab MR tool surface (GITLAB-MR-02).

Registry, router, handlers, exposure and the operator command -- with the
adapter's transport mocked at the client boundary. No test touches the
network, a real credential or the GitLab API.
"""

import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

from harness.tool_primitives import (
    DEFAULT_CAPABILITY_POLICY, Capability, CapabilityPolicy, ExecutionMode,
)
from harness.tool_registry import (
    ToolCategory, ToolMutability, native_tool_specs,
)
from harness.tool_router import (
    ToolExecutionContext, ToolResultStatus, ToolRouter,
)
from state.tracing import TraceEmitter

from cli import operator_input, session_workspace, tool_handlers, tool_routing
from harness.tool_exposure import ToolExposurePolicy
from harness.safeguards.command_policy import credential_paths, holds_credentials

from agent.integration.agent_roles import AgentRole
from agent.integration.agent_runtime import AgentRuntime


PROJECT = "mecatronyx/opencnc/opencn-ng"
TOKEN = "s3cr3t-wiring-token"
HEAD_SHA = "190f78bd99" + "0" * 30
MERGED_SHA = "e6e2793240" + "0" * 30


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
        "web_url": ("https://gitlab.com/mecatronyx/opencnc/opencn-ng"
                    "/-/merge_requests/27"),
    }
    payload.update(overrides)
    return payload


def reply(status, payload=None):
    from harness.gitlab_mr import TransportReply

    body = b"" if payload is None else json.dumps(payload).encode("utf-8")
    return TransportReply(status, body)


class FakeTransport:
    """The adapter's transport, mocked. Records every call."""

    def __init__(self, *replies):
        self._replies = list(replies)
        self.calls = []

    def request(self, method, url, *, headers, body=None, timeout=None):
        self.calls.append((method, url, dict(headers), body))

        if not self._replies:
            raise AssertionError(f"unexpected request: {method} {url}")

        item = self._replies.pop(0)

        if isinstance(item, Exception):
            raise item

        return item

    def methods(self):
        return [call[0] for call in self.calls]

    def urls(self):
        return [call[1] for call in self.calls]


def client(*replies, token=TOKEN):
    from harness.gitlab_mr import GitLabMRClient

    transport = FakeTransport(*replies)
    api = GitLabMRClient(project=PROJECT, token=token,
                         base_url="https://gitlab.com/api/v4",
                         transport=transport)
    return api, transport


def merge_ok_client(**overrides):
    merged = mr_payload(state="merged", detailed_merge_status="merged",
                        merge_commit_sha=MERGED_SHA, **overrides)
    return client(reply(200, mr_payload(**overrides)),
                  reply(200, {}), reply(200, merged))


def project_payload(**overrides):
    """The project GET the CI exception reads its setting from."""
    payload = {"id": 42,
               "only_allow_merge_if_pipeline_succeeds": True}
    payload.update(overrides)
    return payload


CI_RUNNING_MR = {"detailed_merge_status": "ci_still_running",
                 "head_pipeline": {"id": 1, "sha": HEAD_SHA,
                                   "status": "running"}}


def skip_ci_ok_client():
    """The `--skip-ci` happy path over a CI-blocked MR: read MR, read
    setting, relax, verify, poll (still CI, then recomputed mergeable),
    merge, re-read merged, restore, verify restore."""
    merged = mr_payload(state="merged", detailed_merge_status="merged",
                        merge_commit_sha=MERGED_SHA)
    recomputed = mr_payload(detailed_merge_status="can_be_merged",
                            head_pipeline={"id": 1, "sha": HEAD_SHA,
                                           "status": "success"})
    return client(
        reply(200, mr_payload(**CI_RUNNING_MR)),
        reply(200, project_payload()),
        reply(200, {}),
        reply(200, project_payload(only_allow_merge_if_pipeline_succeeds=False)),
        reply(200, mr_payload(**CI_RUNNING_MR)),
        reply(200, recomputed),
        reply(200, {}),
        reply(200, merged),
        reply(200, {}),
        reply(200, project_payload()),
    )


class WiringTestCase(unittest.TestCase):
    """Shared fixtures: session state, client override, context."""

    def setUp(self):
        self._mode = session_workspace.EXECUTION_MODE
        self._policy = session_workspace.CAPABILITY_POLICY
        self._network = tool_handlers.NETWORK_ENABLED
        self._override = tool_handlers.GITLAB_CLIENT_OVERRIDE
        self.addCleanup(self._restore)

    def _restore(self):
        session_workspace.EXECUTION_MODE = self._mode
        session_workspace.CAPABILITY_POLICY = self._policy
        tool_handlers.NETWORK_ENABLED = self._network
        tool_handlers.GITLAB_CLIENT_OVERRIDE = self._override

    def set_mode(self, mode, policy=None):
        session_workspace.EXECUTION_MODE = ExecutionMode(mode)
        session_workspace.CAPABILITY_POLICY = (
            policy if policy is not None
            else session_workspace.CAPABILITY_POLICY)

    def context(self, **kwargs):
        return ToolExecutionContext("task", TraceEmitter(), {}, None,
                                    **kwargs)

    def run_status(self, api, iid=27):
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        return tool_handlers._registered_gitlab_mr_status(
            self.context(), {"iid": iid})

    def run_merge(self, api, iid=27, sha=HEAD_SHA, context=None, **kwargs):
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        return tool_handlers._registered_gitlab_mr_merge(
            context if context is not None else self.context(**kwargs),
            {"iid": iid, "expected_sha": sha})

    def run_merge_skip_ci(self, api, iid=27, sha=HEAD_SHA,
                          context=None, **kwargs):
        """The operator-only exception handler, as `!gitlab merge --skip-ci`
        reaches it: the same gates, a separate keyword, no model surface."""
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        return tool_handlers._registered_gitlab_mr_merge_skip_ci(
            context if context is not None else self.context(**kwargs),
            {"iid": iid, "expected_sha": sha})


class RegistryWiringTests(WiringTestCase):
    def test_specs_declare_the_right_shape(self):
        specs = {spec.name: spec for spec in native_tool_specs()}

        status = specs["gitlab_mr_status"]
        self.assertEqual(status.category, ToolCategory.WEB)
        self.assertEqual(status.mutability, ToolMutability.READ_ONLY)
        self.assertIn("main", status.roles)
        self.assertEqual(sorted(status.input_schema["properties"]), ["iid"])

        merge = specs["gitlab_mr_merge"]
        self.assertEqual(merge.category, ToolCategory.WEB)
        self.assertEqual(merge.mutability, ToolMutability.MUTATING)
        self.assertEqual(merge.required_capabilities, ("gitlab:merge",))
        self.assertEqual(merge.execution_modes, ("ask", "auto"))
        self.assertIn("main", merge.roles)
        self.assertEqual(sorted(merge.input_schema["properties"]),
                         ["expected_sha", "iid"])

    def test_the_model_cannot_supply_url_project_or_token(self):
        for name in ("gitlab_mr_status", "gitlab_mr_merge"):
            spec = next(s for s in native_tool_specs() if s.name == name)
            properties = spec.input_schema["properties"]
            for forbidden in ("url", "project", "token", "mode",
                              "base_url", "endpoint"):
                self.assertNotIn(forbidden, properties, name)

    def test_build_tool_registry_wires_the_handlers(self):
        registry = tool_routing.TOOL_REGISTRY
        self.assertIsNotNone(registry.handler("gitlab_mr_status"))
        self.assertIsNotNone(registry.handler("gitlab_mr_merge"))
        self.assertEqual(
            registry.handler("gitlab_mr_merge"),
            tool_handlers._registered_gitlab_mr_merge)

    def test_capability_is_removed_without_network(self):
        policy = DEFAULT_CAPABILITY_POLICY.without_network()
        self.assertIn(Capability.GITLAB_MERGE,
                      DEFAULT_CAPABILITY_POLICY.ask)
        self.assertIn(Capability.GITLAB_MERGE,
                      DEFAULT_CAPABILITY_POLICY.auto)
        self.assertNotIn(Capability.GITLAB_MERGE, policy.ask)
        self.assertNotIn(Capability.GITLAB_MERGE, policy.auto)
        self.assertNotIn(Capability.GITLAB_MERGE, policy.safe)


class RouterWiringTests(WiringTestCase):
    def test_safe_mode_is_refused_by_the_router_gate(self):
        api, transport = client()
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        self.set_mode("safe")

        context = self.context(execution_mode="safe")
        router = ToolRouter(tool_routing.TOOL_REGISTRY)
        envelope = router.execute(context, "call", "gitlab_mr_merge",
                                  {"iid": 27, "expected_sha": HEAD_SHA})

        self.assertEqual(envelope.status, ToolResultStatus.DENIED)
        self.assertEqual(envelope.error_category, "execution_mode_denied")
        self.assertEqual(transport.calls, [])

    def test_read_only_turn_cannot_merge(self):
        api, transport = client()
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        self.set_mode("auto")

        context = self.context(execution_mode="auto", read_only=True)
        router = ToolRouter(tool_routing.TOOL_REGISTRY)
        envelope = router.execute(context, "call", "gitlab_mr_merge",
                                  {"iid": 27, "expected_sha": HEAD_SHA})

        self.assertEqual(envelope.status, ToolResultStatus.DENIED)
        self.assertEqual(envelope.error_category, "read_only_task")
        self.assertEqual(transport.calls, [])

    def test_status_runs_through_the_router(self):
        api, transport = client(reply(200, mr_payload()))
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        self.set_mode("safe")

        context = self.context(execution_mode="safe")
        router = ToolRouter(tool_routing.TOOL_REGISTRY)
        envelope = router.execute(context, "call", "gitlab_mr_status",
                                  {"iid": 27})

        self.assertEqual(envelope.status, ToolResultStatus.OK)
        self.assertIn("state=opened", envelope.text)
        self.assertEqual(transport.methods(), ["GET"])


class HandlerWiringTests(WiringTestCase):
    def test_status_returns_the_sanitized_view(self):
        api, transport = client(reply(200, mr_payload()))
        self.set_mode("safe")
        result = self.run_status(api)

        self.assertEqual(result.status, ToolResultStatus.OK)
        self.assertIn("!27", result.text)
        self.assertIn("sha=" + HEAD_SHA, result.text)
        self.assertIn("pipeline_status=success", result.text)
        self.assertNotIn(TOKEN, result.text)

    def test_status_denied_without_network(self):
        api, transport = client(reply(200, mr_payload()))
        tool_handlers.NETWORK_ENABLED = False
        result = self.run_status(api)

        self.assertEqual(result.status, ToolResultStatus.DENIED)
        self.assertIn("no-network", result.text)
        self.assertEqual(transport.calls, [])

    def test_merge_denied_in_safe_mode_by_capability(self):
        api, transport = client(reply(200, mr_payload()))
        self.set_mode("safe")
        result = self.run_merge(api)

        self.assertEqual(result.status, ToolResultStatus.DENIED)
        self.assertIn("gitlab:merge", result.text)
        self.assertEqual(transport.calls, [])

    def test_merge_denied_without_network_capability(self):
        api, transport = client(reply(200, mr_payload()))
        self.set_mode("auto", policy=DEFAULT_CAPABILITY_POLICY.without_network())
        result = self.run_merge(api)

        self.assertEqual(result.status, ToolResultStatus.DENIED)
        self.assertEqual(transport.calls, [])

    def test_merge_denied_on_a_read_only_turn(self):
        api, transport = client(reply(200, mr_payload()))
        self.set_mode("auto")
        result = self.run_merge(api, context=self.context(read_only=True))

        self.assertEqual(result.status, ToolResultStatus.DENIED)
        self.assertIn("prohibits changes", result.text)
        self.assertEqual(transport.calls, [])

    def test_merge_denied_on_a_planning_role_turn(self):
        api, transport = client(reply(200, mr_payload()))
        self.set_mode("auto")
        result = self.run_merge(api, context=self.context(role="planning"))

        self.assertEqual(result.status, ToolResultStatus.DENIED)
        self.assertIn("planning", result.text)
        self.assertEqual(transport.calls, [])

    def test_merge_denied_when_a_write_gate_is_closed(self):
        api, transport = client(reply(200, mr_payload()))
        self.set_mode("auto")

        class Decision:
            allowed = False
            reason = "no_plan"
            message = "plan the change first"

        context = self.context(write_gate=lambda _target: Decision())
        result = self.run_merge(api, context=context)

        self.assertEqual(result.status, ToolResultStatus.DENIED)
        self.assertEqual(transport.calls, [])

    def test_merge_auto_runs_and_reports_the_real_state(self):
        api, transport = merge_ok_client()
        self.set_mode("auto")
        result = self.run_merge(api)

        self.assertEqual(result.status, ToolResultStatus.OK)
        self.assertEqual(transport.methods(), ["GET", "PUT", "GET"])
        self.assertIn("OK", result.text)
        self.assertIn(MERGED_SHA, result.text)
        self.assertTrue(result.mutation)
        self.assertNotIn(TOKEN, result.text)
        self.assertNotIn(TOKEN, json.dumps(result.metadata))

    def test_merge_accepted_but_pending_is_not_a_success_claim(self):
        still_open = mr_payload()
        api, transport = client(reply(200, mr_payload()), reply(200, {}),
                                reply(200, still_open))
        self.set_mode("auto")
        result = self.run_merge(api)

        self.assertIn("PENDING", result.text)
        self.assertNotIn(result.text.split(":")[0], ("OK",))
        self.assertFalse(result.mutation)

    def test_merge_stale_sha_blocks_without_mutation(self):
        from harness.gitlab_mr import GitLabMRBlocked

        api, transport = client(reply(200, mr_payload(sha="a" * 40)))
        self.set_mode("auto")
        result = self.run_merge(api)

        self.assertEqual(result.status, ToolResultStatus.FAILED)
        self.assertEqual(transport.methods(), ["GET"])
        self.assertNotIn(TOKEN, result.text)

    def test_merge_auth_error_is_sanitized(self):
        api, transport = client(reply(200, mr_payload()), reply(401))
        self.set_mode("auto")
        result = self.run_merge(api)

        self.assertEqual(result.status, ToolResultStatus.FAILED)
        self.assertNotIn(TOKEN, result.text)

    def test_missing_configuration_is_an_actionable_blocker(self):
        saved = tool_handlers.GITLAB_CLIENT_OVERRIDE
        tool_handlers.GITLAB_CLIENT_OVERRIDE = None
        self.set_mode("auto")

        class BrokenClient:
            @staticmethod
            def from_env():
                from harness.gitlab_mr import GitLabMRConfigError
                raise GitLabMRConfigError(
                    "no GitLab token configured; set SPEAR_GITLAB_TOKEN or "
                    "SPEAR_GITLAB_TOKEN_FILE")

        import harness.gitlab_mr as module
        original = module.GitLabMRClient
        module.GitLabMRClient = BrokenClient
        self.addCleanup(setattr, module, "GitLabMRClient", original)
        tool_handlers._GITLAB_CLIENT.clear()
        self.addCleanup(tool_handlers._GITLAB_CLIENT.clear)

        result = tool_handlers._registered_gitlab_mr_status(
            self.context(), {"iid": 27})

        self.assertEqual(result.status, ToolResultStatus.DENIED)
        self.assertIn("SPEAR_GITLAB_TOKEN", result.text)
        self.assertNotIn(TOKEN, result.text)
        tool_handlers.GITLAB_CLIENT_OVERRIDE = saved


class AskModeTests(WiringTestCase):
    def test_merge_asks_and_the_answer_is_honoured(self):
        api, transport = merge_ok_client()
        self.set_mode("ask")
        approvals = []

        def confirm(prompt):
            approvals.append(prompt)
            return True

        original = session_workspace.confirm
        session_workspace.confirm = confirm
        self.addCleanup(setattr, session_workspace, "confirm", original)

        result = self.run_merge(api)

        self.assertEqual(len(approvals), 1)
        self.assertEqual(result.status, ToolResultStatus.OK)
        self.assertEqual(transport.methods(), ["GET", "PUT", "GET"])

    def test_a_refused_confirmation_merges_nothing(self):
        api, transport = client(reply(200, mr_payload()))
        self.set_mode("ask")

        original = session_workspace.confirm
        session_workspace.confirm = lambda prompt: False
        self.addCleanup(setattr, session_workspace, "confirm", original)

        result = self.run_merge(api)

        self.assertEqual(result.status, ToolResultStatus.DENIED)
        self.assertEqual(transport.calls, [])


class OperatorCommandTests(WiringTestCase):
    def test_skip_ci_operator_only(self):
        from unittest.mock import patch
        api, transport = skip_ci_ok_client()
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        self.set_mode("auto")
        with patch("time.sleep"):
            result = operator_input.handle_bang_command(
                f"!gitlab merge 27 {HEAD_SHA} --skip-ci")
        self.assertIn("OK:", result)
        self.assertIn("restored and verified", result)
        self.assertEqual(transport.methods().count("PUT"), 3)

    def test_model_arguments_cannot_enable_skip_ci(self):
        api, transport = client(reply(200, mr_payload(**CI_RUNNING_MR)))
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        self.set_mode("auto")
        result = tool_handlers._registered_gitlab_mr_merge(
            self.context(), {"iid":27, "expected_sha":HEAD_SHA, "skip_ci":True})
        self.assertIn("pipeline", result.text)
        self.assertEqual(transport.methods(), ["GET"])

    def test_skip_ci_safe_denied(self):
        api, transport = skip_ci_ok_client()
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        self.set_mode("safe")
        result = operator_input.handle_bang_command(
            f"!gitlab merge 27 {HEAD_SHA} --skip-ci")
        self.assertIn("not granted", result)
        self.assertEqual(transport.calls, [])

    def test_status_command_shares_the_handler(self):
        api, transport = client(reply(200, mr_payload()))
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        self.set_mode("safe")

        text = operator_input.handle_bang_command("!gitlab status 27")

        self.assertIn("!27", text)
        self.assertEqual(transport.methods(), ["GET"])

    def test_merge_command_shares_the_handler_and_still_asks(self):
        api, transport = merge_ok_client()
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        self.set_mode("ask")

        prompts = []

        def confirm(prompt):
            prompts.append(prompt)
            return True

        original = session_workspace.confirm
        session_workspace.confirm = confirm
        self.addCleanup(setattr, session_workspace, "confirm", original)

        text = operator_input.handle_bang_command(
            f"!gitlab merge 27 {HEAD_SHA}")

        self.assertEqual(len(prompts), 1)
        self.assertEqual(transport.methods(), ["GET", "PUT", "GET"])
        self.assertIn("OK", text)

    def test_bad_arguments_are_refused_before_any_call(self):
        api, transport = client(reply(200, mr_payload()))
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        self.set_mode("auto")

        for bad in ("!gitlab", "!gitlab status", "!gitlab status 0",
                    "!gitlab status abc", "!gitlab merge 27",
                    "!gitlab merge 27 deadbeef", "!gitlab merge abc " + HEAD_SHA):
            transport.calls.clear()
            operator_input.handle_bang_command(bad)
            self.assertEqual(transport.calls, [], bad)


class ExposureWiringTests(unittest.TestCase):
    def test_status_is_offered_with_web_and_never_offline(self):
        registry = tool_routing.TOOL_REGISTRY
        policy = ToolExposurePolicy()

        view = policy.select(registry, AgentRole.MAIN,
                             objective="merge !27 when it is green",
                             web_enabled=True, gitlab_merge_enabled=True)
        self.assertIn("gitlab_mr_status", view.names)
        self.assertIn("gitlab_mr_merge", view.names)

        view = policy.select(registry, AgentRole.MAIN,
                             objective="merge !27 when it is green",
                             web_enabled=False)
        self.assertNotIn("gitlab_mr_status", view.names)
        self.assertNotIn("gitlab_mr_merge", view.names)

    def test_merge_is_withheld_unless_configured(self):
        registry = tool_routing.TOOL_REGISTRY
        policy = ToolExposurePolicy()

        for objective in ("merge !27 when it is green",
                          "explain the architecture"):
            view = policy.select(registry, AgentRole.MAIN,
                                 objective=objective, web_enabled=True)
            self.assertIn("gitlab_mr_status", view.names, objective)
            self.assertNotIn("gitlab_mr_merge", view.names, objective)

    def test_read_only_turns_never_see_the_merge_tool(self):
        registry = tool_routing.TOOL_REGISTRY
        policy = ToolExposurePolicy()

        view = policy.select(registry, AgentRole.MAIN,
                             objective="merge !27, read-only please",
                             web_enabled=True, gitlab_merge_enabled=True)
        self.assertNotIn("gitlab_mr_merge", view.names)

    def test_specialist_roles_never_see_either_tool(self):
        from agent.integration.agent_roles import explorer_role, reviewer_role

        registry = tool_routing.TOOL_REGISTRY
        policy = ToolExposurePolicy()

        for role in (explorer_role(), reviewer_role()):
            view = policy.select(registry, role, objective="merge !27",
                                 web_enabled=True, gitlab_merge_enabled=True)
            self.assertNotIn("gitlab_mr_status", view.names)
            self.assertNotIn("gitlab_mr_merge", view.names)

    def test_the_coding_toolset_never_carries_the_gitlab_tools(self):
        # The coding core executes only its own HANDLERS (agent/dispatch.py)
        # and cannot dispatch registered non-coding tools, so the coding
        # toolset withholds them; they are available in the non-coding main
        # turns and through !gitlab (both asserted above and below). This
        # documents that boundary rather than redesigning the coding core.
        registry = tool_routing.TOOL_REGISTRY
        policy = ToolExposurePolicy()

        view = policy.select(registry, AgentRole.MAIN,
                             objective="merge !27 when it is green",
                             web_enabled=True, gitlab_merge_enabled=True,
                             toolset="coding")
        self.assertNotIn("gitlab_mr_status", view.names)
        self.assertNotIn("gitlab_mr_merge", view.names)


class CodingCoreDispatchTests(unittest.TestCase):
    def test_the_coding_core_cannot_dispatch_the_gitlab_tools(self):
        # Verified, not assumed: agent/dispatch.HANDLERS holds only the six
        # coding tools, so a gitlab_mr_* call reaching the coding core would
        # be an unknown tool -- never executed. The model tools are reachable
        # only through the non-coding main turns (exposure above) and the
        # operator command (OperatorCommandTests above).
        from agent import dispatch

        self.assertNotIn("gitlab_mr_status", dispatch.HANDLERS)
        self.assertNotIn("gitlab_mr_merge", dispatch.HANDLERS)


class TokenFileCredentialTests(WiringTestCase):
    """GITLAB-MR-03 (1): the configured token file is a credential path."""

    def test_the_configured_token_file_is_a_credential_path(self):
        with tempfile.TemporaryDirectory() as temp:
            token_file = Path(temp) / "gitlab.token"
            token_file.write_text("dummy-token-not-real\n")
            self.addCleanup(os.environ.pop, "SPEAR_GITLAB_TOKEN_FILE", None)
            os.environ["SPEAR_GITLAB_TOKEN_FILE"] = str(token_file)

            paths = credential_paths()
            self.assertIn(os.path.normpath(str(token_file)), paths)
            self.assertTrue(holds_credentials(str(token_file)))

    def test_the_default_state_token_file_is_protected_when_present(self):
        # connect/gitlab.token under the state directory is in
        # _STATE_CREDENTIALS: present it is a credential path, absent it is
        # not invented.
        with tempfile.TemporaryDirectory() as temp:
            state = Path(temp) / "state"
            (state / "connect").mkdir(parents=True)
            self.addCleanup(os.environ.pop, "SPEAR_STATE_DIR", None)
            os.environ["SPEAR_STATE_DIR"] = str(state)

            self.assertFalse(holds_credentials(
                str(state / "connect" / "gitlab.token")))

            token_file = state / "connect" / "gitlab.token"
            token_file.write_text("dummy-token-not-real\n")
            paths = credential_paths()
            self.assertIn(os.path.normpath(str(token_file)), paths)
            self.assertTrue(holds_credentials(str(token_file)))

    def test_a_symlink_to_the_token_file_is_still_a_credential_path(self):
        with tempfile.TemporaryDirectory() as temp:
            token_file = Path(temp) / "real.token"
            token_file.write_text("dummy-token-not-real\n")
            link = Path(temp) / "link.token"
            link.symlink_to(token_file)
            self.addCleanup(os.environ.pop, "SPEAR_GITLAB_TOKEN_FILE", None)
            os.environ["SPEAR_GITLAB_TOKEN_FILE"] = str(link)

            self.assertTrue(holds_credentials(str(link)))
            self.assertTrue(holds_credentials(str(token_file)))


class StatusCapabilityTests(WiringTestCase):
    """GITLAB-MR-03 (3): status honors the NETWORK capability in ASK/AUTO."""

    def test_status_is_refused_in_ask_without_the_network_capability(self):
        api, transport = client(reply(200, mr_payload()))
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        self.set_mode("ask", policy=_no_network_policy())
        result = self.run_status(api)

        self.assertEqual(result.status, ToolResultStatus.DENIED)
        self.assertIn("no-network", result.text)
        self.assertEqual(transport.calls, [])

    def test_status_is_refused_in_auto_without_the_network_capability(self):
        api, transport = client(reply(200, mr_payload()))
        tool_handlers.GITLAB_CLIENT_OVERRIDE = api
        self.set_mode("auto", policy=_no_network_policy())
        result = self.run_status(api)

        self.assertEqual(result.status, ToolResultStatus.DENIED)
        self.assertEqual(transport.calls, [])

    def test_status_still_runs_in_safe_with_the_default_policy(self):
        # SAFE's existing web semantics: the mode adds no capability, and
        # the --no-network flag (checked in _gitlab_operation) is what
        # withholds the read. The default policy in safe mode must not
        # refuse it.
        api, transport = client(reply(200, mr_payload()))
        self.set_mode("safe")
        result = self.run_status(api)

        self.assertEqual(result.status, ToolResultStatus.OK)
        self.assertEqual(transport.methods(), ["GET"])


class MergeAuditTests(WiringTestCase):
    """GITLAB-MR-03 (3): authorized attempts are audited, not only successes."""

    def test_a_blocked_authorized_attempt_is_audited(self):
        api, transport = client(reply(200, mr_payload(sha="a" * 40)))
        self.set_mode("auto")
        records = []
        original = session_workspace.audit_mutation_result
        session_workspace.audit_mutation_result = (
            lambda action, text, **kw: records.append((action, text)))
        self.addCleanup(setattr, session_workspace,
                        "audit_mutation_result", original)

        result = self.run_merge(api)

        self.assertEqual(result.status, ToolResultStatus.FAILED)
        self.assertEqual(len(records), 1, "a blocked attempt was not audited")
        self.assertEqual(records[0][0], "gitlab_mr_merge")
        self.assertNotIn(TOKEN, records[0][1])
        self.assertIn("blocked", records[0][1])

    def test_a_successful_merge_is_audited(self):
        api, transport = merge_ok_client()
        self.set_mode("auto")
        records = []
        original = session_workspace.audit_mutation_result
        session_workspace.audit_mutation_result = (
            lambda action, text, **kw: records.append((action, text)))
        self.addCleanup(setattr, session_workspace,
                        "audit_mutation_result", original)

        result = self.run_merge(api)

        self.assertEqual(result.status, ToolResultStatus.OK)
        self.assertEqual(len(records), 1)
        self.assertNotIn(TOKEN, records[0][1])

    def test_a_denied_merge_before_authorization_is_not_double_audited(self):
        # The capability denial records its own audit (audit_denied_mutation)
        # and never reaches the authorized-attempt audit.
        api, transport = client(reply(200, mr_payload()))
        self.set_mode("safe")
        records = []
        original = session_workspace.audit_mutation_result
        session_workspace.audit_mutation_result = (
            lambda action, text, **kw: records.append((action, text)))
        self.addCleanup(setattr, session_workspace,
                        "audit_mutation_result", original)

        result = self.run_merge(api)

        self.assertEqual(result.status, ToolResultStatus.DENIED)
        self.assertEqual(records, [])
        self.assertEqual(transport.calls, [])


def _no_network_policy():
    return DEFAULT_CAPABILITY_POLICY.without_network()


if __name__ == "__main__":
    unittest.main()