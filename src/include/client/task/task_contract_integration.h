/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Opt-in task contract integration: binds a declared contract to a turn's
 * context, evaluates it against the current tree and reports the result.
 * Scoped evidence is not generic proof: a verified contract says nothing
 * beyond the scope its checks declare.
 */

#ifndef TASK_TASK_CONTRACT_INTEGRATION_H
#define TASK_TASK_CONTRACT_INTEGRATION_H

#include <common/sp.h>
#include <client/task/task_contract_runner.h>

struct agent_context;

/**
 * @brief The trusted declaration and the typed check executor bound to a turn.
 */

struct contract_integration {
	struct task_contract_declaration *declaration;
	task_contract_runner_check_runner_fn executor;
	void *executor_ctx;
};

/**
 * @brief Pairs a declaration with its executor.
 *
 * @param declaration   The contract to execute.
 * @param executor      Confined check executor; may be NULL.
 * @param executor_ctx  State handed to executor.
 * @return The integration.
 */

struct contract_integration *contract_integration_new(
	struct task_contract_declaration *declaration,
	task_contract_runner_check_runner_fn executor, void *executor_ctx);

/**
 * @brief Creates a runner that reads its tree key from a context.
 *
 * The generation is the context's working state mutation generation and the
 * epoch its core source epoch, both read at each use.
 *
 * @param self     Integration.
 * @param context  Turn whose tree the checks describe.
 * @return The runner.
 */

struct contract_runner *contract_integration_make_runner(const struct contract_integration *self,
							 struct agent_context *context);

/**
 * @brief The context's current tree key.
 *
 * @param context  Turn to read.
 * @return The list [mutation generation, core source epoch]; compare with spv_eq().
 */

sp_val *task_contract_integration_tree_key(struct agent_context *context);

/**
 * @brief Binds a contract to a turn and prepares its runner.
 *
 * @param context       Turn to bind.
 * @param declaration   The contract to execute.
 * @param executor      Confined check executor; may be NULL.
 * @param executor_ctx  State handed to executor.
 * @return 0; -1 with a pending error.
 * @exception ValueError when the context already carries a contract.
 */

int task_contract_integration_attach_contract_integration(
	struct agent_context *context, struct task_contract_declaration *declaration,
	task_contract_runner_check_runner_fn executor, void *executor_ctx);

/**
 * @brief Whether a generic project check is replaced by the declared contract.
 *
 * Only auto-probed commands of a coding turn that carries a contract are
 * suppressed; configured project commands always run.
 *
 * @param context  Turn being verified.
 * @param command  The generic check about to run.
 * @return True when the command must be skipped.
 */

bool task_contract_integration_should_suppress_generic_check(struct agent_context *context,
							     const char *command);

/**
 * @brief Evaluates the bound contract at the current tree state.
 *
 * @param context  Turn to evaluate.
 * @return The evaluation, or NULL when no contract is bound; test sp_err().
 * @exception TypeError as contract_runner_evaluate().
 * @exception ValueError as contract_runner_evaluate().
 */

struct contract_evaluation *task_contract_integration_run_contract_checks(
	struct agent_context *context);

/**
 * @brief Evaluates the contract and records on the context what it was evaluated against.
 *
 * The evaluation key is kept only when the tree did not move during the run.
 *
 * @param context  Turn to evaluate.
 * @return The evaluation, or NULL when no contract is bound; test sp_err().
 * @exception TypeError as contract_runner_evaluate().
 * @exception ValueError as contract_runner_evaluate().
 */

struct contract_evaluation *task_contract_integration_get_contract_evaluation(
	struct agent_context *context);

/**
 * @brief Whether the bound contract forbids reporting the turn complete.
 *
 * @param context     Turn to judge; NULL never prevents completion.
 * @param evaluation  Latest evaluation; NULL counts as not verified.
 * @return True when a contract is bound and is not verified for the current tree.
 */

bool task_contract_integration_contract_prevents_completion(
	struct agent_context *context, const struct contract_evaluation *evaluation);

/**
 * @brief The contract's record appended to the turn's answer.
 *
 * @param evaluation  Evaluation to report; may be NULL.
 * @return One line per check and a closing statement, or "" without evaluation.
 */

const char *task_contract_integration_contract_note(const struct contract_evaluation *evaluation);

/**
 * @brief The notice appended to an answer whose contract is not verified.
 *
 * @param context  Turn being finalised.
 * @return The notice, or "" when completion is not prevented.
 */

const char *task_contract_integration_contract_blocks_finalization(struct agent_context *context);

/**
 * @brief Records each check as verification evidence, without claiming coverage.
 *
 * Nothing is recorded once the task is terminal, when the tree moved since the
 * evaluation, or when this exact evaluation was already recorded.
 *
 * @param context     Turn the evidence belongs to.
 * @param evaluation  Evaluation to record.
 * @return 0; -1 with a pending error raised while recording.
 */

int task_contract_integration_record_contract_verification(struct agent_context *context,
							   struct contract_evaluation *evaluation);

#endif
