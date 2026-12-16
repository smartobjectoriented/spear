/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Runs an operator-declared task contract against recorded tree state: binds
 * each declared check to its exact command, runs it through the supplied
 * check runner and records the typed outcome, stamped with the tree key the
 * command faced.
 */

#include <client/task/task_contract_runner.h>

#include <client/evidence/task_contract.h>

static const char *const check_run_status_names[] = { "completed", "blocked" };

/**
 * @brief The wire value of a check run status.
 *
 * @param status  Status to name.
 * @return "completed" or "blocked".
 */

const char *CheckRun::status_str(enum check_run_status status)
{
	return check_run_status_names[status];
}

/**
 * @brief The type name a value is reported under in a type error.
 *
 * @param value  The value; NULL is None.
 * @return "NoneType", "bool", "int", "float", "str", "list", "dict" or "object".
 */

static const char *type_name(const sp_val *value)
{
	switch (spv_kind(value)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return "object";
	}
}

/**
 * @brief Accepts a generation only when it is a non-negative real int.
 *
 * A bool generation is a caller bug, not a recorded mutation count; float and
 * str generations are likewise refused rather than coerced.
 *
 * @param value  The generation as a value.
 * @param what   What it is called in the error message.
 * @param out    Receives the generation.
 * @return 0; -1 with a pending error.
 * @exception TypeError when value is not an int.
 * @exception ValueError when value is negative.
 */

static int validate_generation(const sp_val *value, const char *what, int64_t *out)
{
	if (!spv_is_int(value)) {
		sp_raise(&TypeError, "%s must be a real int, got %s", what, type_name(value));

		return -1;
	}

	if (spv_as_int(value, 0) < 0) {
		sp_raise(&ValueError, "%s must be non-negative", what);

		return -1;
	}

	*out = spv_as_int(value, 0);

	return 0;
}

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

CheckRun *CheckRun::create(enum check_run_status status, sp_val *exit_code,
				   const char *blocked_reason)
{
	CheckRun *self;

	if (exit_code && !spv_is_none(exit_code) && !spv_is_int(exit_code))
		return static_cast<CheckRun*>(sp_raise(&TypeError, "exit_code must be a real int or None, not %s",
				type_name(exit_code)));

	if (spv_is_none(exit_code))
		exit_code = NULL;

	if (status == CHECK_RUN_STATUS_COMPLETED) {
		if (!exit_code)
			return static_cast<CheckRun*>(sp_raise(&ValueError,
					"a completed check run must carry an exit code"));

		if (blocked_reason)
			return static_cast<CheckRun*>(sp_raise(&ValueError, "a completed check run must not be blocked"));
	} else {
		if (exit_code)
			return static_cast<CheckRun*>(sp_raise(&ValueError,
					"a blocked check run must not carry an exit code"));

		if (!blocked_reason || sp_empty(sp_strip(blocked_reason)))
			return static_cast<CheckRun*>(sp_raise(&ValueError,
					"a blocked check run must say why it was blocked"));
	}

	self = SP_NEW(CheckRun);
	self->status = status;
	self->exit_code = exit_code;
	self->blocked_reason = blocked_reason;

	return self;
}

/**
 * @brief Binds a command to a check spec.
 *
 * @param spec     The contract's description of the check.
 * @param command  Shell command that decides it.
 * @return The declared check; NULL with a pending error.
 * @exception ValueError when the command is empty or blank.
 */

DeclaredCheck *DeclaredCheck::create(CheckSpec *spec, const char *command)
{
	DeclaredCheck *self;

	if (sp_empty(sp_strip(command ? command : "")))
		return static_cast<DeclaredCheck*>(sp_raise(&ValueError, "a declared check must bind a non-empty command"));

	self = SP_NEW(DeclaredCheck);
	self->spec = spec;
	self->command = command;

	return self;
}

/**
 * @brief Builds a declaration and validates it.
 *
 * At least one check must be required: a runner over an all-optional contract
 * would produce evidence that can never fail anything.
 *
 * @param contract_id  Identifier of the contract.
 * @param checks       Declared checks (DeclaredCheck *); copied.
 * @return The declaration; NULL with a pending error.
 * @exception ValueError on a duplicate check id, an empty check list, or no
 *            required check.
 */

TaskContractDeclaration *TaskContractDeclaration::create(const char *contract_id,
								  const Vec *checks)
{
	TaskContractDeclaration *self;
	Set *seen = Set::create();
	bool any_required = false;
	size_t i;

	for (i = 0; checks && i < checks->len; i++) {
		const DeclaredCheck *declared =
			SP_VEC_AT(DeclaredCheck, checks, i);

		if (Set::has(seen, declared->spec->check_id))
			return static_cast<TaskContractDeclaration*>(sp_raise(&ValueError, "duplicate check id: %s",
					sp_repr(declared->spec->check_id)));

		Set::add(seen, declared->spec->check_id);
	}

	if (!checks || !checks->len)
		return static_cast<TaskContractDeclaration*>(sp_raise(&ValueError, "a declaration must bind at least one check"));

	for (i = 0; i < checks->len; i++) {
		if (SP_VEC_AT(DeclaredCheck, checks, i)->spec->required)
			any_required = true;
	}

	if (!any_required)
		return static_cast<TaskContractDeclaration*>(sp_raise(&ValueError,
				"a declaration must include at least one required check"));

	self = SP_NEW(TaskContractDeclaration);
	self->contract_id = contract_id;
	self->checks = checks->copy();

	return self;
}

/**
 * @brief The pure contract this declaration executes: same ids, scopes and required flags.
 *
 * @return The contract; NULL with a pending error raised by the contract's own validation.
 * @exception ValueError when the contract refuses the declaration.
 */

TaskContract *TaskContractDeclaration::to_contract() const
{
	Vec *specs = Vec::create();
	size_t i;

	for (i = 0; i < this->checks->len; i++)
		specs->push(SP_VEC_AT(DeclaredCheck, this->checks, i)->spec);

	return TaskContract::create(this->contract_id, specs);
}

/**
 * @brief The bound commands, in declaration order.
 *
 * @return A list of two-item lists [check_id, command].
 */

sp_val *TaskContractDeclaration::commands() const
{
	sp_val *commands = spv_list();
	size_t i;

	for (i = 0; i < this->checks->len; i++) {
		const DeclaredCheck *declared =
			SP_VEC_AT(DeclaredCheck, this->checks, i);

		spv_append(commands, spv_list_of(2, spv_str(declared->spec->check_id),
						 spv_str(declared->command)));
	}

	return commands;
}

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

ContractRunner *ContractRunner::create(TaskContractDeclaration *declaration,
					       task_contract_runner_check_runner_fn runner,
					       void *runner_ctx,
					       task_contract_runner_generation_fn generation,
					       void *generation_ctx,
					       task_contract_runner_source_epoch_fn source_epoch,
					       void *source_epoch_ctx)
{
	ContractRunner *self = SP_NEW(ContractRunner);

	self->_declaration = declaration;
	self->_runner = runner;
	self->_runner_ctx = runner_ctx;
	self->_generation = generation;
	self->_generation_ctx = generation_ctx;
	self->_source_epoch = source_epoch;
	self->_source_epoch_ctx = source_epoch_ctx;
	self->_cache_key = NULL;
	self->_cache = Map::create();

	return self;
}

/**
 * @brief The declaration this runner executes.
 *
 * @return The declaration given at construction.
 */

TaskContractDeclaration *ContractRunner::declaration() const
{
	return this->_declaration;
}

/**
 * @brief Reads and validates the current generation.
 *
 * @param self  Runner.
 * @param out   Receives the generation.
 * @return 0; -1 with a pending error.
 * @exception TypeError when the source gives something other than an int.
 * @exception ValueError when the generation is negative.
 */

static int current_generation(ContractRunner *self, int64_t *out)
{
	sp_val *value = self->_generation(self->_generation_ctx);

	if (!value && sp_err())
		return -1;

	return validate_generation(value, "generation", out);
}

/**
 * @brief The current tree key, [generation, source epoch].
 *
 * @param self  Runner.
 * @return The key; NULL with a pending error.
 * @exception TypeError when the generation is not an int.
 * @exception ValueError when the generation is negative.
 */

static sp_val *current_key(ContractRunner *self)
{
	sp_val *epoch;
	int64_t generation;

	if (current_generation(self, &generation) < 0)
		return NULL;

	if (self->_source_epoch) {
		epoch = self->_source_epoch(self->_source_epoch_ctx);
		if (!epoch && sp_err())
			return NULL;
	} else {
		epoch = spv_int(0);
	}

	return spv_list_of(2, spv_int(generation), epoch);
}

/**
 * @brief Runs one declared command and stamps its outcome.
 *
 * A runner that raises means the check could not be attempted: that is a
 * block, and inventing an exit code from an error would be fabricated
 * evidence.
 *
 * @param self               Runner.
 * @param declared           The check to run.
 * @param before_generation  Generation the command faces.
 * @return The observation; NULL with a pending error.
 * @exception TypeError when the runner returns nothing without an error.
 */

static TaskContractObservation *run_check(ContractRunner *self,
						   const DeclaredCheck *declared,
						   int64_t before_generation)
{
	const char *check_id = declared->spec->check_id;
	CheckRun *result;
	char *reason;

	if (!self->_runner)
		return TaskContractObservation::create(check_id, NULL, before_generation,
						     "no check runner is available");

	result = self->_runner(self->_runner_ctx, declared->command);
	if (!result && sp_err()) {
		if (!sp_err_is(&Exception))
			return NULL;

		reason = sp_fmt("check runner raised %s", sp_err_type()->name);
		sp_err_clear();

		return TaskContractObservation::create(check_id, NULL, before_generation, reason);
	}

	if (!result)
		return static_cast<TaskContractObservation*>(sp_raise(&TypeError, "check runner for %s must return CheckRun, got NoneType",
				sp_repr(check_id)));

	return TaskContractObservation::create(check_id, result->exit_code, before_generation,
					     result->blocked_reason);
}

/**
 * @brief Runs every check, or serves them from the cache under the same key.
 *
 * Seeing a different key invalidates the old cache even when this run is
 * then interrupted or mixed. The key is compared after each command: the
 * observation must carry the tree state the command actually faced, and a
 * tree that moved mid-run leaves observations about no existing tree.
 *
 * @param self   Runner.
 * @param mixed  Receives true when the tree moved while a command ran.
 * @return The observations in declaration order (empty when mixed); NULL with
 *         a pending error.
 */

static Vec *collect(ContractRunner *self, bool *mixed)
{
	Map *observations = Map::create();
	sp_val *key, *after;
	size_t i;

	*mixed = false;
	key = current_key(self);
	if (!key)
		return NULL;

	if (self->_cache_key && spv_eq(self->_cache_key, key))
		return Map::values(self->_cache);

	self->_cache_key = NULL;
	self->_cache = Map::create();

	for (i = 0; i < self->_declaration->checks->len; i++) {
		const DeclaredCheck *declared =
			SP_VEC_AT(DeclaredCheck, self->_declaration->checks, i);
		TaskContractObservation *result;

		result = run_check(self, declared, spv_as_int(spv_at(key, 0), 0));
		if (!result)
			return NULL;

		after = current_key(self);
		if (!after)
			return NULL;

		if (!spv_eq(after, key)) {
			*mixed = true;

			return Vec::create();
		}

		observations->set(declared->spec->check_id, result);
	}

	self->_cache_key = key;
	self->_cache = observations->copy();

	return Map::values(observations);
}

/**
 * @brief Every check blocked at the current generation, for a run that moved the tree.
 *
 * @param self  Runner.
 * @return The observations; NULL with a pending error.
 */

static Vec *mixed_observations(ContractRunner *self)
{
	Vec *observations = Vec::create();
	int64_t generation;
	size_t i;

	if (current_generation(self, &generation) < 0)
		return NULL;

	for (i = 0; i < self->_declaration->checks->len; i++) {
		const DeclaredCheck *declared =
			SP_VEC_AT(DeclaredCheck, self->_declaration->checks, i);
		TaskContractObservation *observation;

		observation = TaskContractObservation::create(
			declared->spec->check_id, NULL, generation,
			"the tree changed while the contract checks ran");
		if (!observation)
			return NULL;

		observations->push(observation);
	}

	return observations;
}

/**
 * @brief Produces observations for every declared check at the current tree state.
 *
 * Served from the cache when the tree key has not moved. When the key moves
 * while the commands run, the remaining commands are skipped and every check
 * comes back blocked at the current generation.
 *
 * @return The observations (TaskContractObservation *), in declaration
 *         order; NULL with a pending error.
 * @exception TypeError when a generation source or the check runner returns
 *            something of the wrong kind.
 * @exception ValueError when a generation is negative.
 */

Vec *ContractRunner::run()
{
	Vec *observations;
	bool mixed;

	observations = collect(this, &mixed);
	if (!observations)
		return NULL;

	return mixed ? mixed_observations(this) : observations;
}

/**
 * @brief Runs or reuses the checks and reduces them against the current generation.
 *
 * @return The evaluation; NULL with a pending error.
 * @exception TypeError as ContractRunner::run().
 * @exception ValueError as ContractRunner::run().
 */

ContractEvaluation *ContractRunner::evaluate()
{
	Vec *observations;
	TaskContract *contract;
	int64_t generation;
	bool mixed;

	observations = collect(this, &mixed);
	if (!observations)
		return NULL;

	if (current_generation(this, &generation) < 0)
		return NULL;

	if (mixed) {
		observations = mixed_observations(this);
		if (!observations)
			return NULL;
	}

	contract = this->_declaration->to_contract();
	if (!contract)
		return NULL;

	return contract->evaluate(observations, generation);
}
