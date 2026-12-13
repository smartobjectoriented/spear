/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Structured failure classification and conservative bounded retry policy.
 */

#ifndef RUNTIME_FAILURE_POLICY_H
#define RUNTIME_FAILURE_POLICY_H

#include <common/sp.h>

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
 * @brief Gives the serialized name of a failure kind.
 *
 * @param kind  Failure kind.
 * @return The name used in state, traces and messages, e.g. "model_error".
 */

const char *failure_kind_str(enum failure_kind kind);

/**
 * @brief Reads a failure kind from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the kind when the name is known.
 * @return true when the name is one of the kinds.
 */

bool failure_kind_parse(const char *text, enum failure_kind *out);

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

struct failure {
	enum failure_kind kind;
	const char *summary;
	const char *action_id;	/**< NULL when no action is involved. */
	sp_val *retryable;	/**< Bool; NULL leaves the decision to the policy. */
};

/**
 * @brief Creates a failure.
 *
 * @param kind       Classification.
 * @param summary    Short description.
 * @param action_id  Action it belongs to; may be NULL.
 * @param retryable  Bool value forcing the answer; NULL when unknown.
 * @return The failure.
 */

struct failure *failure_new(enum failure_kind kind, const char *summary, const char *action_id,
			    sp_val *retryable);

/**
 * @brief Outcome of the retry policy for one failure.
 */

struct retry_decision {
	enum retry_action action;
	int64_t attempt;		/**< Number of the attempt this decision allows. */
	int64_t maximum_attempts;
	const char *reason;
};

/**
 * @brief Tells whether the decision asks for another attempt.
 *
 * @param self  Decision.
 * @return true for a retry or a re-prompt.
 */

bool retry_decision_should_retry(const struct retry_decision *self);

/**
 * @brief Central retry policy; its defaults add no blind tool or permission retry.
 */

struct retry_policy {
	sp_val *maximum_attempts;	/**< Dict: failure kind name -> int. */
};

/**
 * @brief Creates a retry policy.
 *
 * @param maximum_attempts  Dict: failure kind name -> attempts allowed; NULL
 *                          keeps the defaults (no model-error retry, two
 *                          re-prompts of an invalid model turn).
 * @return The policy.
 */

struct retry_policy *retry_policy_new(sp_val *maximum_attempts);

/**
 * @brief Decides what to do after a failure.
 *
 * @param self            Policy.
 * @param failure         What failed.
 * @param prior_attempts  Attempts already made for it.
 * @return The decision; NULL with a pending error on failure.
 * @exception ValueError when prior_attempts is negative.
 */

struct retry_decision *retry_policy_decide(const struct retry_policy *self,
					   const struct failure *failure, int64_t prior_attempts);

/**
 * @brief Classifies a failed tool result.
 *
 * @param status     Status of the result envelope.
 * @param category   Error category of the envelope; may be NULL.
 * @param exit_code  Int exit code of a command; NULL when there is none.
 * @return The failure kind.
 */

enum failure_kind failure_policy_classify_tool_failure(const char *status, const char *category,
						       const sp_val *exit_code);

#endif
