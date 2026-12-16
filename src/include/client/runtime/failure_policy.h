/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Structured failure classification and conservative bounded retry policy.
 */

#ifndef RUNTIME_FAILURE_POLICY_H
#define RUNTIME_FAILURE_POLICY_H

#include <common/sp.h>

class Failure;
class RetryDecision;
class RetryPolicy;

/**
 * @brief What went wrong, as the runtime classifies it.
 */

enum failure_kind {
	FAILURE_KIND_MODEL_ERROR,
	FAILURE_KIND_INVALID_MODEL_TURN,
	FAILURE_KIND_UNKNOWN_TOOL,
	FAILURE_KIND_INVALID_TOOL_ARGUMENTS,
	FAILURE_KIND_TOOL_ERROR,
	FAILURE_KIND_COMMAND_FAILED,
	FAILURE_KIND_TIMEOUT,
	FAILURE_KIND_PERMISSION_DENIED,
	FAILURE_KIND_CONTEXT_OVERFLOW,
	FAILURE_KIND_COMPACTION_FAILED,
	FAILURE_KIND_VERIFICATION_FAILED,
	FAILURE_KIND_INTERRUPTED,
	FAILURE_KIND_BUDGET_EXHAUSTED,
	FAILURE_KIND_STALLED,
	FAILURE_KIND_RUNTIME_ERROR,
	FAILURE_KIND_CHECKPOINT_CONFLICT,
};

/**
 * @brief What the runtime does after a failure.
 */

enum retry_action {
	RETRY_ACTION_RETRY,
	RETRY_ACTION_REPROMPT,
	RETRY_ACTION_DO_NOT_RETRY,
	RETRY_ACTION_TERMINATE,
};

/**
 * @brief Gives the serialized name of a retry action.
 *
 * @param action  Retry action.
 * @return "retry", "reprompt", "do_not_retry" or "terminate".
 */

const char *retry_action_str(enum retry_action action);

/**
 * @brief Reads a retry action from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the action when the name is known.
 * @return true when the name is one of the actions.
 */

bool retry_action_parse(const char *text, enum retry_action *out);

/**
 * @brief One classified failure.
 */

class Failure {
public:
	enum failure_kind kind;
	const char *summary;
	const char *action_id;	/**< NULL when no action is involved. */
	sp_val *retryable;	/**< Bool; NULL leaves the decision to the policy. */

	/**
	 * @brief Gives the serialized name of a failure kind.
	 *
	 * @param kind  Failure kind.
	 * @return The name used in state, traces and messages, e.g. "model_error".
	 */

	static const char *kind_str(enum failure_kind kind);

	/**
	 * @brief Reads a failure kind from its serialized name.
	 *
	 * @param text  Serialized name; may be NULL.
	 * @param out   Receives the kind when the name is known.
	 * @return true when the name is one of the kinds.
	 */

	static bool kind_parse(const char *text, enum failure_kind *out);

	/**
	 * @brief Creates a failure.
	 *
	 * @param kind       Classification.
	 * @param summary    Short description.
	 * @param action_id  Action it belongs to; may be NULL.
	 * @param retryable  Bool value forcing the answer; NULL when unknown.
	 * @return The failure.
	 */

	static Failure *create(enum failure_kind kind, const char *summary,
				      const char *action_id, sp_val *retryable);

	/**
	 * @brief Classifies a failed tool result.
	 *
	 * @param status     Status of the result envelope.
	 * @param category   Error category of the envelope; may be NULL.
	 * @param exit_code  Int exit code of a command; NULL when there is none.
	 * @return The failure kind.
	 */

	static enum failure_kind policy_classify_tool_failure(const char *status,
							      const char *category,
							      const sp_val *exit_code);
};

/**
 * @brief Outcome of the retry policy for one failure.
 */

class RetryDecision {
public:
	enum retry_action action;
	int64_t attempt;		/**< Number of the attempt this decision allows. */
	int64_t maximum_attempts;
	const char *reason;

	/**
	 * @brief Tells whether the decision asks for another attempt.
	 *
	 * @return true for a retry or a re-prompt.
	 */

	bool should_retry() const;
};

/**
 * @brief Central retry policy; its defaults add no blind tool or permission retry.
 */

class RetryPolicy {
public:
	sp_val *maximum_attempts;	/**< Dict: failure kind name -> int. */

	/**
	 * @brief Creates a retry policy.
	 *
	 * @param maximum_attempts  Dict: failure kind name -> attempts allowed; NULL
	 *                          keeps the defaults (no model-error retry, two
	 *                          re-prompts of an invalid model turn).
	 * @return The policy.
	 */

	static RetryPolicy *create(sp_val *maximum_attempts);

	/**
	 * @brief Decides what to do after a failure.
	 *
	 * @param failure         What failed.
	 * @param prior_attempts  Attempts already made for it.
	 * @return The decision; NULL with a pending error on failure.
	 * @exception ValueError when prior_attempts is negative.
	 */

	RetryDecision *decide(const Failure *failure, int64_t prior_attempts) const;
};

#endif
