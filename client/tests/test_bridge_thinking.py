"""The thinking profile of the sessions the ChatGPT bridge starts.

It is the operator's: given to the bridge (spear-connect --thinking), checked
when the bridge starts, stated in every session's environment whatever the
bridge inherited, and out of reach of the client.
"""

import os
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from bridge import chatgpt_bridge as bridge_module  # noqa: E402
from models.thinking import ThinkingConfigurationError, ThinkingPolicy  # noqa: E402

# A stand-in for spear-chat that shows the thinking environment it got.

FAKE_CHAT = textwrap.dedent(r'''
    import os, sys
    print("thinking:", os.environ.get("SPEAR_THINKING"),
          os.environ.get("SPEAR_THINKING_BUDGET"), flush=True)
    sys.stdout.write("\001\033[1m\002> \001\033[0m\002"); sys.stdout.flush()
    sys.stdin.readline()
''')


class SessionsGetTheOperatorsProfile(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        base = Path(self.tmp.name)
        (base / "work").mkdir()
        self.launcher = base / "fake-chat"
        self.launcher.write_text(f"#!{sys.executable}\n{FAKE_CHAT}")
        self.launcher.chmod(0o755)
        self.base = base
        self.bridges = []

    def tearDown(self):
        for bridge in self.bridges:
            bridge.close()

        self.tmp.cleanup()

    def bridge(self, thinking, inherited=None):
        bridge = bridge_module.Bridge(
            launcher=self.launcher, roots=[self.base / "work"], state_dir=self.base / "state",
            log_root=self.base / "state" / "bridge" / "sessions",
            env={**os.environ, **(inherited or {})}, thinking=thinking)
        self.bridges.append(bridge)
        return bridge

    def test_bounded_is_stated_over_what_the_bridge_inherited(self):
        started = self.bridge(ThinkingPolicy("bounded", 4096),
                              {"SPEAR_THINKING": "off", "SPEAR_THINKING_BUDGET": "7"}
                              ).call("start_session", {})

        self.assertIn("thinking: bounded 4096", started["output"])
        self.assertEqual("bounded, 4096 reasoning tokens per model call", started["thinking"])

    def test_unrestricted_drops_an_inherited_budget(self):
        started = self.bridge(ThinkingPolicy("unrestricted"),
                              {"SPEAR_THINKING": "bounded", "SPEAR_THINKING_BUDGET": "512"}
                              ).call("start_session", {})

        self.assertIn("thinking: unrestricted None", started["output"])

    def test_a_client_cannot_choose_the_profile(self):
        bridge = self.bridge(ThinkingPolicy("bounded", 4096))

        for args in (["--thinking", "unrestricted"], ["--thinking=off"],
                     ["--thinking-budget", "100000"]):
            with self.assertRaises(bridge_module.ToolError):
                bridge.call("start_session", {"args": args})


class TheBridgeChecksTheProfileWhenItStarts(unittest.TestCase):
    def test_flags_win_over_the_environment(self):
        policy = bridge_module.operator_thinking("bounded", 4096, {"SPEAR_THINKING": "off"})

        self.assertEqual(("bounded", 4096), (policy.profile, policy.budget))

    def test_without_flags_the_environment_then_unrestricted(self):
        self.assertEqual("off", bridge_module.operator_thinking(
            None, None, {"SPEAR_THINKING": "off"}).profile)
        self.assertEqual("unrestricted", bridge_module.operator_thinking(None, None, {}).profile)

    def test_a_profile_that_does_not_hold_is_refused_not_replaced(self):
        for profile, budget in (("bounded", None), ("unrestricted", 4096), (None, 4096),
                                ("bounded", 0)):
            with self.subTest(profile=profile, budget=budget):
                with self.assertRaises(ThinkingConfigurationError):
                    bridge_module.operator_thinking(profile, budget, {})

    def test_the_command_line_refuses_a_bounded_profile_without_a_budget(self):
        with self.assertRaises(SystemExit):
            bridge_module.main(["--thinking", "bounded", "--port", "0"])


if __name__ == "__main__":
    unittest.main()
