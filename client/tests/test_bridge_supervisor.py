"""The bridge's bounded local-supervisor tools (SUP-MCP-01).

The tools over an explicit, finite, operator-authored plan: supervisor_status
reads the durable state, supervisor_start launches through the
spear-supervisor launcher. Everything runs against test-private temporary
directories and a fake launcher script: no live bridge, no live supervisor,
no shared /state, no credential of anyone's. What is checked: the plan and
session validation, the explicit reviewer with no default and no silent
switch, the credential staying controller-side (never a tool argument,
never in the answer, never in the bridge's log), the conflict refusal, and
the secret-free status.
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import textwrap
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from bridge import chatgpt_bridge as bridge_module  # noqa: E402

# A stand-in for /usr/local/bin/spear-supervisor: prints what it was given
# (argv, and the environment as a key's PRESENCE only), then exits 0 or 1.
# It never starts a real supervisor, so nothing dispatches to a worker.

FAKE_LAUNCHER = textwrap.dedent('''\
    import os, sys
    key = os.environ.get("SPEAR_SUPERVISOR_OPENAI_API_KEY", "")
    print("args:", " ".join(sys.argv[1:]))
    print("openai_key_set:", "yes" if key else "no")
    print("bridge_token_set:", "yes" if os.environ.get("SPEAR_BRIDGE_TOKEN") else "no")
    print("api_base:", os.environ.get("SPEAR_API_BASE", ""))
    print("openai_model:", os.environ.get("SPEAR_SUPERVISOR_OPENAI_MODEL", ""))
    print("state_dir:", os.environ.get("SPEAR_STATE_DIR", ""))
    sys.exit(1 if os.environ.get("FAKE_LAUNCHER_FAIL") else 0)
''')


def plan_document(session="sess0001", message="do the thing",
                  accepts=None, extra=None):
    document = {"session": session, "group": "supervision",
                "items": [{"message": message,
                           "accepts": accepts or {"kind": "manual"}}]}
    document.update(extra or {})

    return document


class SupervisorToolsTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        base = Path(self.tmp.name)
        self.base = base
        self.work = base / "work"
        self.work.mkdir()
        self.state = base / "state"
        self.run_dir = base / "run"
        self.run_dir.mkdir()

        self.launcher = base / "fake-spear-supervisor"
        self.launcher.write_text(f"#!{sys.executable}\n{FAKE_LAUNCHER}")
        self.launcher.chmod(0o755)

        self.plan_path = base / "plan.json"
        self.plan_path.write_text(json.dumps(plan_document()))

        # The tools launch SUPERVISOR_LAUNCHER; the tests point it at the
        # fake launcher for their own process, and restore it after.

        original = bridge_module.SUPERVISOR_LAUNCHER
        bridge_module.SUPERVISOR_LAUNCHER = str(self.launcher)
        self.addCleanup(setattr, bridge_module, "SUPERVISOR_LAUNCHER", original)

    def bridge(self, **environ):
        """A bridge over a private state, with a clean operator
        environment plus what the test names. SPEAR_SUPERVISOR_OPENAI_API_KEY
        and the bridge token are never inherited from this machine."""
        env = {key: value for key, value in os.environ.items()
               if not key.startswith("SPEAR_")}
        env.update({
            "SPEAR_STATE_DIR": str(self.state),
            "SPEAR_SUPERVISOR_RUN": str(self.run_dir),
            "SPEAR_BRIDGE_TOKEN": "s3cret-bridge-token",
            **environ})

        return bridge_module.Bridge(
            launcher="/bin/false", roots=[self.work], state_dir=self.state,
            log_root=self.state / "bridge" / "sessions", env=env)

    # ── supervisor_status ──

    def test_status_reports_not_running_without_state(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)

        got = bridge.call("supervisor_status", {})

        self.assertFalse(got["running"])
        self.assertIsNone(got["pid"])
        self.assertIsNone(got["state"])

    def test_status_carries_only_the_safe_state_document(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)
        home = self.state / "supervisor"
        home.mkdir(parents=True)
        (home / "state.json").write_text(json.dumps({
            "schema_version": 1, "controller": "waiting",
            "plan_fingerprint": "f" * 64, "session": "sess0001",
            "items": [{"id": "item-1", "state": "review", "turn": 1,
                       "message": "the plan's own text never leaves here"}]}))

        got = bridge.call("supervisor_status", {})
        text = json.dumps(got)

        self.assertFalse(got["running"])
        self.assertEqual("waiting", got["state"]["controller"])
        self.assertEqual("f" * 16, got["state"]["plan_fingerprint"])
        self.assertEqual("sess0001", got["state"]["session"])
        self.assertEqual("review", got["state"]["items"][0]["state"])
        self.assertNotIn("the plan's own text", text)
        self.assertNotIn("s3cret", text)

    def test_status_never_carries_the_token(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)

        text = json.dumps(bridge.call("supervisor_status", {}))

        self.assertNotIn("s3cret-bridge-token", text)

    # ── supervisor_start: plan and session validation ──

    def test_start_needs_a_plan(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)

        with self.assertRaises(bridge_module.ToolError) as raised:
            bridge.call("supervisor_start", {"reviewer": "predicate"})

        self.assertIn("plan_path", str(raised.exception))

    def test_a_missing_plan_is_refused(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)

        with self.assertRaises(bridge_module.ToolError) as raised:
            bridge.call("supervisor_start",
                        {"plan_path": str(self.base / "nope.json"),
                         "reviewer": "predicate"})

        self.assertIn("does not exist", str(raised.exception))

    def test_a_plan_that_is_not_one_is_refused(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)
        self.plan_path.write_text(json.dumps({"session": "sess0001"}))

        with self.assertRaises(bridge_module.ToolError) as raised:
            bridge.call("supervisor_start",
                        {"plan_path": str(self.plan_path),
                         "reviewer": "predicate"})

        self.assertIn("not a runnable plan", str(raised.exception))

    def test_the_reviewer_is_explicit_and_never_defaulted(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)

        with self.assertRaises(bridge_module.ToolError) as raised:
            bridge.call("supervisor_start", {"plan_path": str(self.plan_path)})

        self.assertIn("reviewer", str(raised.exception))

    def test_an_unknown_reviewer_is_refused(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)

        with self.assertRaises(bridge_module.ToolError) as raised:
            bridge.call("supervisor_start",
                        {"plan_path": str(self.plan_path), "reviewer": "gpt4"})

        self.assertIn("reviewer", str(raised.exception))

    def test_the_worker_session_names_the_plan_in_the_launch(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)
        self.plan_path.write_text(json.dumps(
            plan_document(session="sess0001", message="check the build")))

        got = bridge.call("supervisor_start",
                          {"plan_path": str(self.plan_path),
                           "reviewer": "predicate"})

        self.assertEqual("sess0001", got["session"])
        self.assertIn("--worker sess0001", got["output"])
        self.assertIn("--reviewer predicate", got["output"])
        self.assertEqual(1, got["items"])
        self.assertNotIn("check the build", got["output"])
        self.assertNotIn("s3cret-bridge-token", got["output"])

    def test_a_refusal_is_reported_as_a_refusal(self):
        bridge = self.bridge(FAKE_LAUNCHER_FAIL="1")
        self.addCleanup(bridge.close)

        with self.assertRaises(bridge_module.ToolError) as raised:
            bridge.call("supervisor_start",
                        {"plan_path": str(self.plan_path),
                         "reviewer": "predicate"})

        self.assertIn("refused to start", str(raised.exception))

    # ── the credential stays controller-side ──

    def test_a_key_is_never_a_tool_argument(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)

        # The schema forbids extra arguments; the tool refuses them too.

        with self.assertRaises(bridge_module.ToolError):
            bridge.call("supervisor_start",
                        {"plan_path": str(self.plan_path),
                         "reviewer": "openai",
                         "api_key": "sk-secret-should-not-be-accepted"})

    def test_the_openai_reviewer_needs_the_configuration_it_may_not_invent(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)

        # No key in the environment: refused, never silently switched. The
        # model IS named here, so the refusal names the key, not the model.

        keyed = self.bridge(SPEAR_SUPERVISOR_OPENAI_MODEL="gpt-test")
        self.addCleanup(keyed.close)

        with self.assertRaises(bridge_module.ToolError) as raised:
            keyed.call("supervisor_start",
                       {"plan_path": str(self.plan_path),
                        "reviewer": "openai"})

        self.assertIn("SPEAR_SUPERVISOR_OPENAI_API_KEY", str(raised.exception))

        # No model named anywhere: refused, never defaulted.

        with self.assertRaises(bridge_module.ToolError) as raised:
            bridge.call("supervisor_start",
                        {"plan_path": str(self.plan_path),
                         "reviewer": "openai"})

        self.assertIn("SPEAR_SUPERVISOR_OPENAI_MODEL", str(raised.exception))

    def test_the_local_reviewer_is_refused_without_an_endpoint(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)

        with self.assertRaises(bridge_module.ToolError) as raised:
            bridge.call("supervisor_start",
                        {"plan_path": str(self.plan_path),
                         "reviewer": "local"})

        self.assertIn("SPEAR_API_BASE", str(raised.exception))

    def test_a_configured_openai_reviewer_starts_and_keeps_the_key_out_of_the_answer(self):
        bridge = self.bridge(
            SPEAR_SUPERVISOR_OPENAI_API_KEY="sk-operator-only",
            SPEAR_SUPERVISOR_OPENAI_MODEL="gpt-test")
        self.addCleanup(bridge.close)

        got = bridge.call("supervisor_start",
                          {"plan_path": str(self.plan_path),
                           "reviewer": "openai"})

        # The launcher saw the key through its environment only...

        self.assertIn("openai_key_set: yes", got["output"])
        self.assertIn("openai_model: gpt-test", got["output"])

        # ... and neither the key nor the bridge's token is in the answer.

        for secret in ("sk-operator-only", "s3cret-bridge-token"):
            self.assertNotIn(secret, json.dumps(got))

    def test_the_launch_never_carries_the_bridges_own_token(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)

        got = bridge.call("supervisor_start",
                          {"plan_path": str(self.plan_path),
                           "reviewer": "predicate"})

        # The supervisor reads the token from the state file, as the
        # operator's terminal launch does: the bridge's own SPEAR_BRIDGE_TOKEN
        # is not put into its environment.

        self.assertIn("bridge_token_set: no", got["output"])

    # ── one supervisor at a time ──

    def running_supervisor(self):
        """A process whose /proc/cmdline carries local_supervisor.py, and
        its pid: the recorded pid supervisor_alive() accepts."""
        fake = self.base / "local_supervisor.py"
        fake.write_text("import time\ntime.sleep(60)\n")
        process = subprocess.Popen(
            [sys.executable, str(fake)], stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL)
        self.addCleanup(lambda: (process.kill(), process.wait()))

        # The cmdline carries local_supervisor.py once it execs; wait for
        # that, bounded, rather than hope 0.1s is enough.

        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            try:
                if b"local_supervisor.py" in (
                        Path(f"/proc/{process.pid}/cmdline").read_bytes()):
                    return process.pid
            except OSError:
                pass
            time.sleep(0.02)

        self.fail("the stand-in supervisor never execed")

    def test_a_recorded_pid_of_a_running_supervisor_is_a_conflict(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)
        (self.run_dir / "supervisor.pid").write_text(str(self.running_supervisor()))

        with self.assertRaises(bridge_module.ToolError) as raised:
            bridge.call("supervisor_start",
                        {"plan_path": str(self.plan_path),
                         "reviewer": "predicate"})

        self.assertIn("already runs", str(raised.exception))

    def test_a_stale_pid_file_is_not_a_running_supervisor(self):
        bridge = self.bridge()
        self.addCleanup(bridge.close)

        # A pid that exists but does not run the supervisor (pid 1 here):
        # the cmdline check refuses it, and the start proceeds.

        (self.run_dir / "supervisor.pid").write_text("1")

        got = bridge.call("supervisor_start",
                          {"plan_path": str(self.plan_path),
                           "reviewer": "predicate"})

        self.assertIn("--worker sess0001", got["output"])

    def test_the_launcher_itself_refuses_a_second_start(self):
        # What the real spear-supervisor does when one runs: its own check
        # says so and it exits non-zero. The tool reports that refusal.

        refusing = self.base / "refusing-launcher"
        refusing.write_text("#!/bin/sh\necho 'a supervisor already runs (pid 4242): "
                            "stop it first' >&2\nexit 1\n")
        refusing.chmod(0o755)
        bridge = self.bridge()
        self.addCleanup(bridge.close)

        # The refusing launcher, not the fake one: the tool's own module
        # constant names it for this call.

        with self.assertRaises(bridge_module.ToolError) as raised:
            bridge._supervisor_start(
                {"plan_path": str(self.plan_path), "reviewer": "predicate"},
                launcher=str(refusing))

        self.assertIn("refused to start", str(raised.exception))
        self.assertIn("already runs", str(raised.exception))


if __name__ == "__main__":
    unittest.main()