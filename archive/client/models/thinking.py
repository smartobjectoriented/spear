"""How much the model may think before it answers: the operator's choice.

Three profiles, set by SPEAR_THINKING (--thinking):

  unrestricted  the request says nothing about thinking: the server's
                template and configuration decide (SPEAR's behaviour so far);
  off           the chat template's enable_thinking=false: no reasoning;
  bounded       thinking_budget_tokens=N per model call (SPEAR_THINKING_BUDGET,
                --thinking-budget), which llama.cpp enforces by closing the
                reasoning at N tokens and letting the answer or tool call follow.

The budget bounds the reasoning of one call. It is not the reply cap
(SPEAR_MAX_TOKENS, reasoning and answer together) and not the context
window. bounded has no default budget: a profile that is asked for and
cannot be applied is a configuration error, never a quiet change of profile.
"""

from __future__ import annotations

import os
from dataclasses import dataclass

PROFILES = ("unrestricted", "off", "bounded")


class ThinkingConfigurationError(ValueError):
    pass


@dataclass(frozen=True)
class ThinkingPolicy:
    profile: str = "unrestricted"
    budget: int | None = None

    def __post_init__(self):
        if self.profile not in PROFILES:
            raise ThinkingConfigurationError(
                f"SPEAR_THINKING={self.profile!r}: expected one of {', '.join(PROFILES)}")

        if self.profile == "bounded":
            if self.budget is None or self.budget < 1:
                raise ThinkingConfigurationError(
                    "SPEAR_THINKING=bounded needs SPEAR_THINKING_BUDGET, a number of "
                    "reasoning tokens per model call of at least 1")
        elif self.budget is not None:
            raise ThinkingConfigurationError(
                f"SPEAR_THINKING_BUDGET is set but SPEAR_THINKING is {self.profile!r}: "
                f"a budget applies only to SPEAR_THINKING=bounded")

    @classmethod
    def from_env(cls, environ=None) -> "ThinkingPolicy":
        environ = os.environ if environ is None else environ
        profile = (environ.get("SPEAR_THINKING") or "unrestricted").strip().lower()
        budget = (environ.get("SPEAR_THINKING_BUDGET") or "").strip()

        try:
            value = int(budget) if budget else None
        except ValueError:
            raise ThinkingConfigurationError(
                f"SPEAR_THINKING_BUDGET={budget!r} is not a number of tokens") from None

        return cls(profile, value)

    def request_fields(self) -> dict:
        """The fields this profile adds to a llama.cpp chat completion."""
        if self.profile == "off":
            return {"chat_template_kwargs": {"enable_thinking": False}}

        if self.profile == "bounded":
            return {"thinking_budget_tokens": self.budget}

        return {}

    def reached(self, reasoning_tokens: int | None) -> bool | None:
        """Whether a call's reasoning ran into the budget, or None if unknown.

        A budget that closes the reasoning leaves it at the budget or one
        token short (the forced end tag), so both count as reached.
        """
        if self.profile != "bounded" or reasoning_tokens is None:
            return None

        return reasoning_tokens >= self.budget - 1

    def describe(self) -> str:
        if self.profile == "bounded":
            return f"bounded, {self.budget} reasoning tokens per model call"

        if self.profile == "off":
            return "off (enable_thinking=false)"

        return "unrestricted (the server's default)"

    def as_metadata(self) -> dict:
        return {"profile": self.profile, "budget": self.budget}
