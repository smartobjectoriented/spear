/* SPDX-License-Identifier: Apache-2.0 */
/*
 * How much the model may think before it answers: the operator's choice.
 *
 * Three profiles, set by SPEAR_THINKING (--thinking): "unrestricted" says
 * nothing about thinking and lets the server decide, "off" asks the chat
 * template for enable_thinking=false, "bounded" sends thinking_budget_tokens=N
 * per model call (SPEAR_THINKING_BUDGET, --thinking-budget).
 *
 * The budget bounds the reasoning of one call. It is neither the reply cap
 * (SPEAR_MAX_TOKENS) nor the context window. "bounded" has no default budget:
 * a profile that is asked for and cannot be applied is a configuration error,
 * never a quiet change of profile.
 */

#ifndef MODELS_THINKING_H
#define MODELS_THINKING_H

#include <common/sp.h>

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

const struct sp_strv *thinking_profiles(void);

/**
 * @brief The thinking profile of a session and, for "bounded", its budget.
 *
 * Immutable once built: always obtained from thinking_policy_new() or
 * thinking_policy_from_env(), which validate it.
 */

struct thinking_policy {
	const char *profile; /**< One of thinking_profiles(). */
	sp_val *budget;      /**< Reasoning tokens per model call (int); NULL unless bounded. */
};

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

struct thinking_policy *thinking_policy_new(const char *profile, const sp_val *budget);

/**
 * @brief Reads the policy from SPEAR_THINKING and SPEAR_THINKING_BUDGET.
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

struct thinking_policy *thinking_policy_from_env(const sp_val *env);

/**
 * @brief The fields this profile adds to a llama.cpp chat completion.
 *
 * @param self  The policy.
 * @return A fresh dict: {"chat_template_kwargs": {"enable_thinking": false}}
 *         for "off", {"thinking_budget_tokens": N} for "bounded", empty
 *         otherwise.
 */

sp_val *thinking_policy_request_fields(const struct thinking_policy *self);

/**
 * @brief Whether a call's reasoning ran into the budget.
 *
 * A budget that closes the reasoning leaves it at the budget or one token
 * short (the forced end tag), so both count as reached.
 *
 * @param self              The policy.
 * @param reasoning_tokens  Reasoning tokens of the call (int), or NULL when
 *                          the server did not report them.
 * @return A bool value, or NULL when unknown: the profile is not "bounded"
 *         or the count is NULL.
 */

sp_val *thinking_policy_reached(const struct thinking_policy *self, const sp_val *reasoning_tokens);

/**
 * @brief The policy in words, for banners and session headers.
 *
 * @param self  The policy.
 * @return A one-line description.
 */

char *thinking_policy_describe(const struct thinking_policy *self);

/**
 * @brief The policy as recorded with a call's measurements.
 *
 * @param self  The policy.
 * @return A fresh dict {"profile": str, "budget": int or None}.
 */

sp_val *thinking_policy_as_metadata(const struct thinking_policy *self);

#endif
