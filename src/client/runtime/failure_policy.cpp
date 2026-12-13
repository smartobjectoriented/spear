/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Structured failure classification and conservative bounded retry policy.
 */

#include <client/runtime/failure_policy.h>

static const char *const failure_kind_names[] = {
	"model_error", /* FAILURE_KIND_MODEL_ERROR */
	"invalid_model_turn", /* FAILURE_KIND_INVALID_MODEL_TURN */
	"unknown_tool", /* FAILURE_KIND_UNKNOWN_TOOL */
	"invalid_tool_arguments", /* FAILURE_KIND_INVALID_TOOL_ARGUMENTS */
	"tool_error", /* FAILURE_KIND_TOOL_ERROR */
	"command_failed", /* FAILURE_KIND_COMMAND_FAILED */
	"timeout", /* FAILURE_KIND_TIMEOUT */
	"permission_denied", /* FAILURE_KIND_PERMISSION_DENIED */
	"context_overflow", /* FAILURE_KIND_CONTEXT_OVERFLOW */
	"compaction_failed", /* FAILURE_KIND_COMPACTION_FAILED */
	"verification_failed", /* FAILURE_KIND_VERIFICATION_FAILED */
	"interrupted", /* FAILURE_KIND_INTERRUPTED */
	"budget_exhausted", /* FAILURE_KIND_BUDGET_EXHAUSTED */
	"stalled", /* FAILURE_KIND_STALLED */
	"runtime_error", /* FAILURE_KIND_RUNTIME_ERROR */
	"checkpoint_conflict", /* FAILURE_KIND_CHECKPOINT_CONFLICT */
};
static_assert(FAILURE_KIND_MODEL_ERROR == 0 && FAILURE_KIND_INVALID_MODEL_TURN == 1 &&
	      FAILURE_KIND_UNKNOWN_TOOL == 2 && FAILURE_KIND_INVALID_TOOL_ARGUMENTS == 3 &&
	      FAILURE_KIND_TOOL_ERROR == 4 && FAILURE_KIND_COMMAND_FAILED == 5 &&
	      FAILURE_KIND_TIMEOUT == 6 && FAILURE_KIND_PERMISSION_DENIED == 7 &&
	      FAILURE_KIND_CONTEXT_OVERFLOW == 8 && FAILURE_KIND_COMPACTION_FAILED == 9 &&
	      FAILURE_KIND_VERIFICATION_FAILED == 10 && FAILURE_KIND_INTERRUPTED == 11 &&
	      FAILURE_KIND_BUDGET_EXHAUSTED == 12 && FAILURE_KIND_STALLED == 13 &&
	      FAILURE_KIND_RUNTIME_ERROR == 14 && FAILURE_KIND_CHECKPOINT_CONFLICT == 15,
	      "the table follows the order of its enum");

static const char *const retry_action_names[] = {
	"retry", /* RETRY_ACTION_RETRY */
	"reprompt", /* RETRY_ACTION_REPROMPT */
	"do_not_retry", /* RETRY_ACTION_DO_NOT_RETRY */
	"terminate", /* RETRY_ACTION_TERMINATE */
};
static_assert(RETRY_ACTION_RETRY == 0 && RETRY_ACTION_REPROMPT == 1 &&
	      RETRY_ACTION_DO_NOT_RETRY == 2 && RETRY_ACTION_TERMINATE == 3,
	      "the table follows the order of its enum");

/**
 * @brief Gives the serialized name of a failure kind.
 *
 * @param kind  Failure kind.
 * @return The name used in state, traces and messages, e.g. "model_error".
 */

const char *failure_kind_str(enum failure_kind kind)
{
	if ((size_t)kind >= SP_ARRAY_LEN(failure_kind_names))
		return NULL;

	return failure_kind_names[kind];
}

/**
 * @brief Reads a failure kind from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the kind when the name is known.
 * @return true when the name is one of the kinds.
 */

bool failure_kind_parse(const char *text, enum failure_kind *out)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(failure_kind_names); i++) {
		if (sp_streq(text, failure_kind_names[i])) {
			*out = (enum failure_kind)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Gives the serialized name of a retry action.
 *
 * @param action  Retry action.
 * @return "retry", "reprompt", "do_not_retry" or "terminate".
 */

const char *retry_action_str(enum retry_action action)
{
	if ((size_t)action >= SP_ARRAY_LEN(retry_action_names))
		return NULL;

	return retry_action_names[action];
}

/**
 * @brief Reads a retry action from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the action when the name is known.
 * @return true when the name is one of the actions.
 */

bool retry_action_parse(const char *text, enum retry_action *out)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(retry_action_names); i++) {
		if (sp_streq(text, retry_action_names[i])) {
			*out = (enum retry_action)i;

			return true;
		}
	}

	return false;
}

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
			    sp_val *retryable)
{
	struct failure *self = SP_NEW(struct failure);

	self->kind = kind;
	self->summary = summary;
	self->action_id = action_id;
	self->retryable = retryable;

	return self;
}

/**
 * @brief Builds a retry decision.
 *
 * @param action            What to do.
 * @param attempt           Attempt number the decision stands for.
 * @param maximum_attempts  Attempts the policy allows for the kind.
 * @param reason            Why.
 * @return The decision.
 */

static struct retry_decision *retry_decision_new(enum retry_action action, int64_t attempt,
						 int64_t maximum_attempts, const char *reason)
{
	struct retry_decision *self = SP_NEW(struct retry_decision);

	self->action = action;
	self->attempt = attempt;
	self->maximum_attempts = maximum_attempts;
	self->reason = reason;

	return self;
}

/**
 * @brief Tells whether the decision asks for another attempt.
 *
 * @param self  Decision.
 * @return true for a retry or a re-prompt.
 */

bool retry_decision_should_retry(const struct retry_decision *self)
{
	return self->action == RETRY_ACTION_RETRY || self->action == RETRY_ACTION_REPROMPT;
}

/**
 * @brief Creates a retry policy.
 *
 * @param maximum_attempts  Dict: failure kind name -> attempts allowed; NULL
 *                          keeps the defaults (no model-error retry, two
 *                          re-prompts of an invalid model turn).
 * @return The policy.
 */

struct retry_policy *retry_policy_new(sp_val *maximum_attempts)
{
	struct retry_policy *self = SP_NEW(struct retry_policy);

	/*
	 * The default surfaces provider failures: a caller opts into a bounded
	 * transient-model retry explicitly.
	 */

	if (!maximum_attempts)
		maximum_attempts = spv_dict_of(
			failure_kind_names[FAILURE_KIND_MODEL_ERROR], spv_int(0),
			failure_kind_names[FAILURE_KIND_INVALID_MODEL_TURN], spv_int(2), NULL);

	self->maximum_attempts = maximum_attempts;

	return self;
}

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
					   const struct failure *failure, int64_t prior_attempts)
{
	enum retry_action action;
	int64_t maximum;
	bool terminal;

	if (prior_attempts < 0)
		return static_cast<struct retry_decision*>(sp_raise(&ValueError, "prior_attempts cannot be negative"));

	maximum = spv_get_int(self->maximum_attempts, failure_kind_str(failure->kind), 0);

	if (spv_is_bool(failure->retryable) && !spv_truthy(failure->retryable))
		maximum = 0;

	if (prior_attempts < maximum) {
		action = failure->kind == FAILURE_KIND_INVALID_MODEL_TURN ? RETRY_ACTION_REPROMPT
									  : RETRY_ACTION_RETRY;

		return retry_decision_new(action, prior_attempts + 1, maximum,
					  failure_kind_str(failure->kind));
	}

	terminal = failure->kind == FAILURE_KIND_INTERRUPTED ||
		   failure->kind == FAILURE_KIND_BUDGET_EXHAUSTED ||
		   failure->kind == FAILURE_KIND_STALLED ||
		   failure->kind == FAILURE_KIND_RUNTIME_ERROR;

	return retry_decision_new(terminal ? RETRY_ACTION_TERMINATE : RETRY_ACTION_DO_NOT_RETRY,
				  prior_attempts, maximum,
				  maximum ? "retry limit reached" : "not retryable");
}

/**
 * @brief Classifies a failed tool result.
 *
 * @param status     Status of the result envelope.
 * @param category   Error category of the envelope; may be NULL.
 * @param exit_code  Int exit code of a command; NULL when there is none.
 * @return The failure kind.
 */

enum failure_kind failure_policy_classify_tool_failure(const char *status, const char *category,
						       const sp_val *exit_code)
{
	const char *value = sp_lower(sp_or(category, sp_or(status, "")));

	if (sp_contains(value, "permission") || sp_streq(status, "denied"))
		return FAILURE_KIND_PERMISSION_DENIED;

	if (sp_streq(status, "unknown_tool"))
		return FAILURE_KIND_UNKNOWN_TOOL;

	if (sp_streq(status, "invalid_arguments"))
		return FAILURE_KIND_INVALID_TOOL_ARGUMENTS;

	if (sp_streq(status, "timeout") || sp_contains(value, "timeout"))
		return FAILURE_KIND_TIMEOUT;

	if (!spv_is_none(exit_code) && !spv_eq(exit_code, spv_int(0)))
		return FAILURE_KIND_COMMAND_FAILED;

	return FAILURE_KIND_TOOL_ERROR;
}
