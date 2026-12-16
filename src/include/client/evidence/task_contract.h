/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Task-scoped verification contract over recorded tool evidence.
 *
 * The contract is declared before execution: an immutable set of required and
 * optional check ids, each with an explicit scope. Evaluation consumes only
 * recorded observations -- an exit status plus the mutation generation at
 * which it was taken -- never a model claim that something passed.
 *
 * Three failure modes this exists to prevent:
 *
 *  - A scoped success stays scoped: a required check that passed under its
 *    own scope does not waive a broader relevant check that failed.
 *  - Stale evidence never passes: an observation taken before the last
 *    recorded mutation is not evidence about the current tree.
 *  - Missing is unverified, not passed.
 *
 * Optional checks that are externally blocked are reported separately, so a
 * blocked broader validation never masquerades as a waived relevant failure.
 * The check set is frozen at construction. This module holds no runtime state.
 */

#ifndef EVIDENCE_TASK_CONTRACT_H
#define EVIDENCE_TASK_CONTRACT_H

#include <common/sp.h>

class CheckResult;
class CheckSpec;
class ContractEvaluation;
class TaskContract;
class TaskContractObservation;

/**
 * @brief Evaluation result for a single contract check.
 */

enum check_status {
	CHECK_STATUS_VERIFIED,
	CHECK_STATUS_UNVERIFIED,
	CHECK_STATUS_STALE,
	CHECK_STATUS_FAILED,
	CHECK_STATUS_BLOCKED,
};

/**
 * @brief Gives the stored spelling of a check status.
 *
 * @param status  The status.
 * @return "verified", "unverified", "stale", "failed" or "blocked".
 */

const char *check_status_str(enum check_status status);

/**
 * @brief Whole-contract result.
 *
 * CONTRACT_OUTCOME_BLOCKED_EXTERNAL is reserved for a contract whose only
 * problem is a current externally blocked optional check; the required scope
 * still passed.
 */

enum contract_outcome {
	CONTRACT_OUTCOME_VERIFIED,
	CONTRACT_OUTCOME_UNVERIFIED,
	CONTRACT_OUTCOME_FAILED,
	CONTRACT_OUTCOME_BLOCKED_EXTERNAL,
};

/**
 * @brief Gives the stored spelling of a contract outcome.
 *
 * @param outcome  The outcome.
 * @return "verified", "unverified", "failed" or "blocked_external".
 */

const char *contract_outcome_str(enum contract_outcome outcome);

/**
 * @brief One declared check, fixed before execution begins.
 */

class CheckSpec {
public:
	const char *check_id;
	bool required;
	const char *scope;

	/**
	 * @brief Declares one check.
	 *
	 * @param check_id  Identifier of the check.
	 * @param required  Whether the contract cannot be verified without it.
	 * @param scope     What the check covers.
	 * @return The check; NULL with a pending error on failure.
	 * @exception ValueError when `check_id` or `scope` is empty or blank.
	 */

	static CheckSpec *create(const char *check_id, bool required, const char *scope);
};

/**
 * @brief A recorded outcome of a check at some mutation generation.
 */

class TaskContractObservation {
public:
	const char *check_id;

	/** Exit status of the tool that ran the check, as an int value; NULL when none. */

	sp_val *exit_code;

	int64_t generation;

	/**
	 * Why the check could not be attempted, for a reason outside the task;
	 * NULL when it was. Never a pass and never a failure of the task itself.
	 */

	const char *blocked_reason;

	/**
	 * @brief Records one observation.
	 *
	 * A bool, float or string exit code is a caller bug, not a recorded status:
	 * none may silently pass as exit 0.
	 *
	 * @param check_id        Check the observation answers.
	 * @param exit_code       Exit status, an int value; NULL when there is none.
	 * @param generation      Mutation generation the observation was taken at.
	 * @param blocked_reason  Why the check could not be attempted; NULL by default.
	 * @return The observation; NULL with a pending error on failure.
	 * @exception TypeError when `exit_code` is a value of another kind than int.
	 * @exception ValueError when `generation` is negative.
	 */

	static TaskContractObservation *create(const char *check_id, sp_val *exit_code,
							int64_t generation,
							const char *blocked_reason);
};

/**
 * @brief The result of one check of a contract.
 */

class CheckResult {
public:
	const char *check_id;
	bool required;
	const char *scope;
	enum check_status status;
	const char *detail;                            /**< Why the check has this status. */
	TaskContractObservation *observation; /**< The one that counted; may be NULL. */

	/**
	 * @brief Creates the result of one check.
	 *
	 * @param check_id     Identifier of the check.
	 * @param required     Whether the check is required.
	 * @param scope        What the check covers.
	 * @param status       Its status.
	 * @param detail       Why it has this status.
	 * @param observation  The observation that counted; NULL for none.
	 * @return The result.
	 */

	static CheckResult *create(const char *check_id, bool required, const char *scope,
					   enum check_status status, const char *detail,
					   TaskContractObservation *observation);
};

/**
 * @brief The evaluation of a whole contract.
 */

class ContractEvaluation {
public:
	enum contract_outcome outcome;
	Vec *results; /**< CheckResult *, in declaration order. */

	/**
	 * @brief Creates an evaluation.
	 *
	 * @param outcome  The whole-contract outcome.
	 * @param results  The per-check results (CheckResult *).
	 * @return The evaluation.
	 */

	static ContractEvaluation *create(enum contract_outcome outcome,
						  Vec *results);

	/**
	 * @brief Gives the checks that ran and failed.
	 *
	 * @return The results (CheckResult *) of status CHECK_STATUS_FAILED.
	 */

	Vec *failed() const;

	/**
	 * @brief Gives the checks whose evidence predates the current tree.
	 *
	 * @return The results (CheckResult *) of status CHECK_STATUS_STALE.
	 */

	Vec *stale() const;

	/**
	 * @brief Gives the checks with no usable evidence.
	 *
	 * @return The results (CheckResult *) of status CHECK_STATUS_UNVERIFIED.
	 */

	Vec *unverified() const;

	/**
	 * @brief Gives the optional checks that could not be attempted.
	 *
	 * @return The results (CheckResult *) of status CHECK_STATUS_BLOCKED
	 *         that are not required.
	 */

	Vec *blocked_optional() const;

	/**
	 * @brief Gives the checks that passed on the current tree.
	 *
	 * @return The results (CheckResult *) of status CHECK_STATUS_VERIFIED.
	 */

	Vec *verified() const;
};

/**
 * @brief An immutable declared contract: required and optional checks.
 *
 * Tree edits move the mutation generation forward and invalidate
 * observations; they do not change the contract.
 */

class TaskContract {
public:
	const char *contract_id;
	Vec *checks; /**< CheckSpec *, in declaration order. */

	/**
	 * @brief Declares a contract.
	 *
	 * The checks are copied, so a later change of the caller's vector cannot
	 * change the contract. A contract whose everything is optional can never be
	 * failed by missing evidence, hence the required check.
	 *
	 * @param contract_id  Identifier of the contract.
	 * @param checks       The declared checks (CheckSpec *).
	 * @return The contract; NULL with a pending error on failure.
	 * @exception ValueError when `contract_id` is empty or blank, when a check id
	 *            is declared twice, when there is no check, or when none of them
	 *            is required.
	 */

	static TaskContract *create(const char *contract_id, const Vec *checks);

	/**
	 * @brief Gives the checks the contract cannot be verified without.
	 *
	 * @return The required checks (CheckSpec *), in declaration order.
	 */

	Vec *required_checks() const;

	/**
	 * @brief Gives the checks that only inform.
	 *
	 * @return The optional checks (CheckSpec *), in declaration order.
	 */

	Vec *optional_checks() const;

	/**
	 * @brief Gives the declaration of one check.
	 *
	 * @param check_id  Identifier of the check.
	 * @return The check; NULL with a pending error when it is not declared.
	 * @exception KeyError when the contract declares no such check.
	 */

	CheckSpec *spec_for(const char *check_id) const;

	/**
	 * @brief Reduces recorded observations to per-check results.
	 *
	 * Only the latest observation per check id counts. An observation older than
	 * `current_generation` is stale: the tree moved after the evidence was taken,
	 * so it can neither pass nor fail the current state, a blocked observation
	 * included. A blocked observation is recorded as blocked, never as verified.
	 *
	 * @param observations        The recorded observations
	 *                            (TaskContractObservation *); NULL reads as none.
	 * @param current_generation  Mutation generation of the tree now.
	 * @return The evaluation; NULL with a pending error on failure.
	 * @exception ValueError when `current_generation` is negative, or when an
	 *            observation is from a later generation.
	 */

	ContractEvaluation *evaluate(const Vec *observations,
					     int64_t current_generation) const;
};

#endif
