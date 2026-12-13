/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Runs an operator-declared task contract against recorded tree state.
 *
 * Each declared check is bound to one exact command, run through a supplied
 * check runner, and recorded as a typed outcome: the command's real exit
 * status, or a typed blocked reason. Command output is never parsed, nothing
 * comes from the model, and the check set cannot change after declaration.
 *
 * The tree key, the list [mutation generation, source epoch], is captured
 * before each command and compared after it. A run during which the key moved describes
 * no tree that exists: its observations are discarded, nothing is cached and
 * every check comes back blocked. Only a complete run under one stable key is
 * cached, and only for that latest key.
 */

#ifndef TASK_TASK_CONTRACT_RUNNER_H
#define TASK_TASK_CONTRACT_RUNNER_H

#include <common/sp.h>

struct check_spec;
struct contract_evaluation;
struct task_contract;

/**
 * @brief Whether a declared command ran to an exit status or could not be attempted.
 */

enum check_run_status {
	CHECK_RUN_STATUS_COMPLETED,
	CHECK_RUN_STATUS_BLOCKED,
};

/**
 * @brief The wire value of a check run status.
 *
 * @param status  Status to name.
 * @return "completed" or "blocked".
 */

const char *check_run_status_str(enum check_run_status status);

/**
 * @brief The typed outcome of executing one declared command.
 *
 * The exit code is the command's own, carried by the runner and never derived
 * from output. A blocked reason says the check could not be attempted at all:
 * it never comes with an exit code and is never a pass.
 */

struct check_run {
	enum check_run_status status;
	sp_val *exit_code;		/**< int, or NULL when blocked */
	const char *blocked_reason;	/**< NULL when completed */
};

/**
 * @brief Builds a check run and validates it.
 *
 * @param status          Completed or blocked.
 * @param exit_code       The exit status as an int value; NULL for none.
 * @param blocked_reason  Why the check could not run; NULL for none.
 * @return The check run; NULL with a pending error when it is inconsistent.
 * @exception TypeError when exit_code is not a real int (a bool is refused).
 * @exception ValueError when a completed run lacks an exit code or carries a
 *            reason, or a blocked run carries an exit code or no reason.
 */

struct check_run *check_run_new(enum check_run_status status, sp_val *exit_code,
				const char *blocked_reason);

/**
 * @brief One check as declared: the contract spec plus its exact command.
 *
 * The command is bound at declaration time and is the only one that will ever
 * run for this check id.
 */

struct declared_check {
	struct check_spec *spec;
	const char *command;
};

/**
 * @brief Binds a command to a check spec.
 *
 * @param spec     The contract's description of the check.
 * @param command  Shell command that decides it.
 * @return The declared check; NULL with a pending error.
 * @exception ValueError when the command is empty or blank.
 */

struct declared_check *declared_check_new(struct check_spec *spec, const char *command);

/**
 * @brief The trusted declaration: a contract id plus check-to-command bindings.
 */

struct task_contract_declaration {
	const char *contract_id;
	struct sp_vec *checks;		/**< struct declared_check * */
};

/**
 * @brief Builds a declaration and validates it.
 *
 * At least one check must be required: a runner over an all-optional contract
 * would produce evidence that can never fail anything.
 *
 * @param contract_id  Identifier of the contract.
 * @param checks       Declared checks (struct declared_check *); copied.
 * @return The declaration; NULL with a pending error.
 * @exception ValueError on a duplicate check id, an empty check list, or no
 *            required check.
 */

struct task_contract_declaration *task_contract_declaration_new(const char *contract_id,
								 const struct sp_vec *checks);

/**
 * @brief The pure contract this declaration executes: same ids, scopes and required flags.
 *
 * @param self  Declaration.
 * @return The contract; NULL with a pending error raised by the contract's own validation.
 * @exception ValueError when the contract refuses the declaration.
 */

struct task_contract *task_contract_declaration_to_contract(
	const struct task_contract_declaration *self);

/**
 * @brief The bound commands, in declaration order.
 *
 * @param self  Declaration.
 * @return A list of two-item lists [check_id, command].
 */

sp_val *task_contract_declaration_commands(const struct task_contract_declaration *self);

/**
 * @brief Executes one bound command.
 *
 * The runner is expected to confine the command itself. Returning NULL with a
 * pending error means the check could not be attempted and is recorded as
 * blocked; returning NULL without one is a contract violation of the runner.
 *
 * @param ctx      The runner's own state.
 * @param command  The declared command, verbatim.
 * @return The typed outcome.
 */

typedef struct check_run *(*task_contract_runner_check_runner_fn)(void *ctx, const char *command);

/**
 * @brief Source of the current mutation generation.
 *
 * Returned as a value so that anything other than a non-negative real int is
 * refused instead of coerced.
 *
 * @param ctx  The source's own state.
 * @return The generation; test sp_err() after the call.
 */

typedef sp_val *(*task_contract_runner_generation_fn)(void *ctx);

/**
 * @brief Source of the current source epoch, whatever the runtime stamps on source changes.
 *
 * @param ctx  The source's own state.
 * @return The epoch, NULL included; test sp_err() after the call.
 */

typedef sp_val *(*task_contract_runner_source_epoch_fn)(void *ctx);

/**
 * @brief Executes a declared contract and records generation-stamped evidence.
 *
 * The fields are the runner's own state; use the functions below.
 */

struct contract_runner {
	struct task_contract_declaration *_declaration;
	task_contract_runner_check_runner_fn _runner;	/**< NULL blocks every check */
	void *_runner_ctx;
	task_contract_runner_generation_fn _generation;
	void *_generation_ctx;
	task_contract_runner_source_epoch_fn _source_epoch;	/**< NULL reads as epoch 0 */
	void *_source_epoch_ctx;
	sp_val *_cache_key;		/**< [generation, source epoch]; NULL when nothing cached */
	struct sp_map *_cache;		/**< check id -> struct task_contract_observation * */
};

/**
 * @brief Creates a runner over a declaration.
 *
 * @param declaration       The contract to execute.
 * @param runner            Confined check executor; NULL means none is available,
 *                          which blocks every check and never passes or fails one.
 * @param runner_ctx        State handed to runner.
 * @param generation        Source of the mutation generation.
 * @param generation_ctx    State handed to generation.
 * @param source_epoch      Source of the source epoch; NULL for a constant 0.
 * @param source_epoch_ctx  State handed to source_epoch.
 * @return The runner, with an empty cache.
 */

struct contract_runner *contract_runner_new(struct task_contract_declaration *declaration,
					    task_contract_runner_check_runner_fn runner,
					    void *runner_ctx,
					    task_contract_runner_generation_fn generation,
					    void *generation_ctx,
					    task_contract_runner_source_epoch_fn source_epoch,
					    void *source_epoch_ctx);

/**
 * @brief The declaration this runner executes.
 *
 * @param self  Runner.
 * @return The declaration given at construction.
 */

struct task_contract_declaration *contract_runner_declaration(const struct contract_runner *self);

/**
 * @brief Produces observations for every declared check at the current tree state.
 *
 * Served from the cache when the tree key has not moved. When the key moves
 * while the commands run, the remaining commands are skipped and every check
 * comes back blocked at the current generation.
 *
 * @param self  Runner.
 * @return The observations (struct task_contract_observation *), in declaration
 *         order; NULL with a pending error.
 * @exception TypeError when a generation source or the check runner returns
 *            something of the wrong kind.
 * @exception ValueError when a generation is negative.
 */

struct sp_vec *contract_runner_run(struct contract_runner *self);

/**
 * @brief Runs or reuses the checks and reduces them against the current generation.
 *
 * @param self  Runner.
 * @return The evaluation; NULL with a pending error.
 * @exception TypeError as contract_runner_run().
 * @exception ValueError as contract_runner_run().
 */

struct contract_evaluation *contract_runner_evaluate(struct contract_runner *self);

#endif
