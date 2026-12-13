"""The thinking profile every coding-core call is sent with.

The deployed llama.cpp honours the chat template's enable_thinking=false and
its own thinking_budget_tokens; a profile that cannot be applied stops the
session rather than being replaced by another.
"""

from __future__ import annotations

import os
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from models import model_backend  # noqa: E402
from models.model_backend import (  # noqa: E402
    ModelBackendConfigurationError, OpenAICompatibleBackend, complete_raw_messages,
)
from models.thinking import ThinkingConfigurationError, ThinkingPolicy  # noqa: E402


def sent_with(policy):
    sent = {}
    client = SimpleNamespace(chat=SimpleNamespace(completions=SimpleNamespace(
        create=lambda **kwargs: sent.update(kwargs) or iter(()))))
    complete_raw_messages(client, model="qwen3", messages=[{"role": "user", "content": "x"}],
                          tools=[], max_tokens=512, thinking=policy)
    return sent


class Profiles(unittest.TestCase):
    def test_each_profile_has_its_request_fields(self):
        self.assertEqual({}, ThinkingPolicy().request_fields())
        self.assertEqual({"chat_template_kwargs": {"enable_thinking": False}},
                         ThinkingPolicy("off").request_fields())
        self.assertEqual({"thinking_budget_tokens": 2048},
                         ThinkingPolicy("bounded", 2048).request_fields())

    def test_the_environment_selects_it(self):
        policy = ThinkingPolicy.from_env({"SPEAR_THINKING": "Bounded",
                                          "SPEAR_THINKING_BUDGET": "512"})

        self.assertEqual(("bounded", 512), (policy.profile, policy.budget))
        self.assertEqual("unrestricted", ThinkingPolicy.from_env({}).profile)

    def test_what_cannot_be_applied_is_refused_not_replaced(self):
        for environ in ({"SPEAR_THINKING": "bounded"},
                        {"SPEAR_THINKING": "bounded", "SPEAR_THINKING_BUDGET": "0"},
                        {"SPEAR_THINKING": "bounded", "SPEAR_THINKING_BUDGET": "lots"},
                        {"SPEAR_THINKING": "off", "SPEAR_THINKING_BUDGET": "512"},
                        {"SPEAR_THINKING": "minimal"}):
            with self.subTest(environ=environ), self.assertRaises(ThinkingConfigurationError):
                ThinkingPolicy.from_env(environ)

    def test_a_backend_will_not_start_on_a_profile_it_cannot_apply(self):
        with mock.patch.dict(os.environ, {"SPEAR_THINKING": "bounded"}):
            with self.assertRaises(ModelBackendConfigurationError):
                OpenAICompatibleBackend(object())

            with self.assertRaises(ModelBackendConfigurationError):
                model_backend.AnthropicBackend(client=object())

        with mock.patch.dict(os.environ, {"SPEAR_THINKING": "bounded",
                                          "SPEAR_THINKING_BUDGET": "512"}):
            with self.assertRaisesRegex(ModelBackendConfigurationError, "Anthropic"):
                model_backend.AnthropicBackend(client=object())

            self.assertEqual("bounded, 512 reasoning tokens per model call",
                             OpenAICompatibleBackend(object()).thinking_label)


class Request(unittest.TestCase):
    def test_bounded_sends_the_budget_beside_the_reply_cap(self):
        sent = sent_with(ThinkingPolicy("bounded", 512))

        self.assertEqual(512, sent["extra_body"]["thinking_budget_tokens"])
        self.assertEqual(512, sent["max_tokens"])

    def test_off_disables_the_template_thinking(self):
        sent = sent_with(ThinkingPolicy("off"))

        self.assertEqual({"enable_thinking": False}, sent["extra_body"]["chat_template_kwargs"])

    def test_unrestricted_says_nothing_about_thinking(self):
        extra = sent_with(ThinkingPolicy()).get("extra_body") or {}

        self.assertNotIn("chat_template_kwargs", extra)
        self.assertNotIn("thinking_budget_tokens", extra)


if __name__ == "__main__":
    unittest.main()
