/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * How much the model may think before it answers: the operator's choice.
 *
 * Three profiles, set by SPEARKA_THINKING (--thinking): "unrestricted" says
 * nothing about thinking and lets the server decide, "off" asks the chat
 * template for enable_thinking=false, "bounded" sends thinking_budget_tokens=N
 * per model call (SPEARKA_THINKING_BUDGET, --thinking-budget).
 */

#include <client/models/thinking.h>

#include <common/sp_fs.h>

SP_EXC_DEFINE(ThinkingConfigurationError, ValueError);

/**
 * @brief The accepted profile names, in order: unrestricted, off, bounded.
 *
 * @return A shared vector the caller must not modify.
 */

const Strv *thinking_profiles(void)
{
	static Strv *profiles;

	if (!profiles)
		profiles = Strv::of("unrestricted", "off", "bounded", NULL);

	return profiles;
}

/**
 * @brief Checks a freshly filled policy, as its construction does.
 *
 * @param self  The policy to check.
 * @return 0, or -1 with a pending error.
 * @exception ThinkingConfigurationError when the profile is unknown, when
 *            "bounded" has no budget of at least 1, or when a budget is given
 *            to another profile.
 */

static int post_init(const ThinkingPolicy *self)
{
	if (!thinking_profiles()->contains(self->profile))
		return SP_RAISE_INT(&ThinkingConfigurationError,
				    "SPEARKA_THINKING=%s: expected one of %s",
				    sp_repr(self->profile), sp_join(", ", thinking_profiles()));

	if (sp_streq(self->profile, "bounded")) {
		if (!self->budget || spv_as_float(self->budget, 0.0) < 1)
			return SP_RAISE_INT(&ThinkingConfigurationError,
					    "SPEARKA_THINKING=bounded needs SPEARKA_THINKING_BUDGET, "
					    "a number of reasoning tokens per model call of at "
					    "least 1");
	} else if (self->budget) {
		return SP_RAISE_INT(&ThinkingConfigurationError,
				    "SPEARKA_THINKING_BUDGET is set but SPEARKA_THINKING is %s: "
				    "a budget applies only to SPEARKA_THINKING=bounded",
				    sp_repr(self->profile));
	}

	return 0;
}

/**
 * @brief Builds a validated policy.
 *
 * @param profile  Profile name; NULL stands for "unrestricted".
 * @param budget   Reasoning tokens per call as an int value, or NULL for none.
 * @return The policy; NULL with a pending error when it cannot be applied.
 * @exception ThinkingConfigurationError when the profile is unknown, when
 *            "bounded" has no budget of at least 1, or when a budget is given
 *            to another profile.
 */

ThinkingPolicy *ThinkingPolicy::create(const char *profile, const sp_val *budget)
{
	ThinkingPolicy *self = SP_NEW(ThinkingPolicy);

	self->profile = sp_strdup(profile ? profile : "unrestricted");
	self->budget = spv_copy(budget);

	if (post_init(self) < 0)
		return NULL;

	return self;
}

/**
 * @brief Reads the policy from SPEARKA_THINKING and SPEARKA_THINKING_BUDGET.
 *
 * The profile is stripped and lowercased; an empty or absent one is
 * "unrestricted". An empty budget is no budget.
 *
 * @param env  Dict of variable names to string values; NULL reads the
 *             process environment.
 * @return The policy; NULL with a pending error.
 * @exception ThinkingConfigurationError when the budget is not an integer or
 *            the resulting policy is invalid.
 */

ThinkingPolicy *ThinkingPolicy::from_env(const sp_val *env)
{
	const char *profile, *budget;
	sp_val *value = NULL;
	int64_t number;

	if (!env)
		env = sp_environ();

	profile = sp_lower(sp_strip(spv_str_or(spv_get(env, "SPEARKA_THINKING"), "unrestricted")));
	budget = sp_strip(spv_str_or(spv_get(env, "SPEARKA_THINKING_BUDGET"), ""));

	if (!sp_empty(budget)) {
		if (!sp_parse_int(budget, &number))
			return static_cast<ThinkingPolicy*>(sp_raise(&ThinkingConfigurationError,
					"SPEARKA_THINKING_BUDGET=%s is not a number of tokens",
					sp_repr(budget)));

		value = spv_int(number);
	}

	return ThinkingPolicy::create(profile, value);
}

/**
 * @brief The fields this profile adds to a llama.cpp chat completion.
 *
 * @return A fresh dict: {"chat_template_kwargs": {"enable_thinking": false}}
 *         for "off", {"thinking_budget_tokens": N} for "bounded", empty
 *         otherwise.
 */

sp_val *ThinkingPolicy::request_fields() const
{
	if (sp_streq(this->profile, "off"))
		return spv_dict_of("chat_template_kwargs",
				   spv_dict_of("enable_thinking", spv_bool(false), NULL), NULL);

	if (sp_streq(this->profile, "bounded"))
		return spv_dict_of("thinking_budget_tokens", spv_copy(this->budget), NULL);

	return spv_dict();
}

/**
 * @brief Whether a call's reasoning ran into the budget.
 *
 * A budget that closes the reasoning leaves it at the budget or one token
 * short (the forced end tag), so both count as reached.
 *
 * @param reasoning_tokens  Reasoning tokens of the call (int), or NULL when
 *                          the server did not report them.
 * @return A bool value, or NULL when unknown: the profile is not "bounded"
 *         or the count is NULL.
 */

sp_val *ThinkingPolicy::reached(const sp_val *reasoning_tokens) const
{
	if (!sp_streq(this->profile, "bounded") || !reasoning_tokens)
		return NULL;

	return spv_bool(spv_as_float(reasoning_tokens, 0.0) >= spv_as_float(this->budget, 0.0) - 1);
}

/**
 * @brief The policy in words, for banners and session headers.
 *
 * @return A one-line description.
 */

char *ThinkingPolicy::describe() const
{
	if (sp_streq(this->profile, "bounded"))
		return sp_fmt("bounded, %s reasoning tokens per model call",
			      spv_to_str(this->budget));

	if (sp_streq(this->profile, "off"))
		return sp_strdup("off (enable_thinking=false)");

	return sp_strdup("unrestricted (the server's default)");
}

/**
 * @brief The policy as recorded with a call's measurements.
 *
 * @return A fresh dict {"profile": str, "budget": int or None}.
 */

sp_val *ThinkingPolicy::as_metadata() const
{
	return spv_dict_of("profile", spv_str(this->profile), "budget", spv_copy(this->budget),
			   NULL);
}
