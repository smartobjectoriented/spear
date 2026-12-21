/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * How much the model may think before it answers: the operator's choice.
 *
 * Three profiles, set by SPEARKA_THINKING (--thinking): "unrestricted" says
 * nothing about thinking and lets the server decide, "off" asks the chat
 * template for enable_thinking=false, "bounded" sends thinking_budget_tokens=N
 * per model call (SPEARKA_THINKING_BUDGET, --thinking-budget).
 *
 * The budget bounds the reasoning of one call. It is neither the reply cap
 * (SPEARKA_MAX_TOKENS) nor the context window. "bounded" has no default budget:
 * a profile that is asked for and cannot be applied is a configuration error,
 * never a quiet change of profile.
 */

#ifndef MODELS_THINKING_H
#define MODELS_THINKING_H

#include <common/sp.h>

class ThinkingPolicy;

/**
 * @brief A thinking profile that cannot be applied as configured.
 *
 * Derives from ValueError.
 */

SP_EXC_DECLARE(ThinkingConfigurationError);

/**
 * @brief The accepted profile names, in order: unrestricted, off, bounded.
 *
 * @return A shared vector the caller must not modify.
 */

const Strv *thinking_profiles(void);

/**
 * @brief The thinking profile of a session and, for "bounded", its budget.
 *
 * Immutable once built: always obtained from ThinkingPolicy::create() or
 * ThinkingPolicy::from_env(), which validate it.
 */

class ThinkingPolicy {
public:
	const char *profile; /**< One of thinking_profiles(). */
	sp_val *budget;      /**< Reasoning tokens per model call (int); NULL unless bounded. */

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

	static ThinkingPolicy *create(const char *profile, const sp_val *budget);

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

	static ThinkingPolicy *from_env(const sp_val *env);

	/**
	 * @brief The fields this profile adds to a llama.cpp chat completion.
	 *
	 * @return A fresh dict: {"chat_template_kwargs": {"enable_thinking": false}}
	 *         for "off", {"thinking_budget_tokens": N} for "bounded", empty
	 *         otherwise.
	 */

	sp_val *request_fields() const;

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

	sp_val *reached(const sp_val *reasoning_tokens) const;

	/**
	 * @brief The policy in words, for banners and session headers.
	 *
	 * @return A one-line description.
	 */

	char *describe() const;

	/**
	 * @brief The policy as recorded with a call's measurements.
	 *
	 * @return A fresh dict {"profile": str, "budget": int or None}.
	 */

	sp_val *as_metadata() const;
};

#endif
