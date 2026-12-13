/* SPDX-License-Identifier: Apache-2.0 */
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

const char *check_run_status_str(enum check_run_status status)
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

struct check_run *check_run_new(enum check_run_status status, sp_val *exit_code,
				const char *blocked_reason)
{
	struct check_run *self;

	if (exit_code && !spv_is_none(exit_code) && !spv_is_int(exit_code))
		return static_cast<struct check_run*>(sp_raise(&TypeError, "exit_code must be a real int or None, not %s",
				type_name(exit_code)));

	if (spv_is_none(exit_code))
		exit_code = NULL;

	if (status == CHECK_RUN_STATUS_COMPLETED) {
		if (!exit_code)
			return static_cast<struct check_run*>(sp_raise(&ValueError,
					"a completed check run must carry an exit code"));

		if (blocked_reason)
			return static_cast<struct check_run*>(sp_raise(&ValueError, "a completed check run must not be blocked"));
	} else {
		if (exit_code)
			return static_cast<struct check_run*>(sp_raise(&ValueError,
					"a blocked check run must not carry an exit code"));

		if (!blocked_reason || sp_empty(sp_strip(blocked_reason)))
			return static_cast<struct check_run*>(sp_raise(&ValueError,
					"a blocked check run must say why it was blocked"));
	}

	self = SP_NEW(struct check_run);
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

struct declared_check *declared_check_new(struct check_spec *spec, const char *command)
{
	struct declared_check *self;

	if (sp_empty(sp_strip(command ? command : "")))
		return static_cast<struct declared_check*>(sp_raise(&ValueError, "a declared check must bind a non-empty command"));

	self = SP_NEW(struct declared_check);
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
 * @param checks       Declared checks (struct declared_check *); copied.
 * @return The declaration; NULL with a pending error.
 * @exception ValueError on a duplicate check id, an empty check list, or no
 *            required check.
 */

struct task_contract_declaration *task_contract_declaration_new(const char *contract_id,
								 const struct sp_vec *checks)
{
	struct task_contract_declaration *self;
	struct sp_set *seen = sp_set_new();
	bool any_required = false;
	size_t i;

	for (i = 0; checks && i < checks->len; i++) {
		const struct declared_check *declared =
			SP_VEC_AT(struct declared_check, checks, i);

		if (sp_set_has(seen, declared->spec->check_id))
			return static_cast<struct task_contract_declaration*>(sp_raise(&ValueError, "duplicate check id: %s",
					sp_repr(declared->spec->check_id)));

		sp_set_add(seen, declared->spec->check_id);
	}

	if (!checks || !checks->len)
		return static_cast<struct task_contract_declaration*>(sp_raise(&ValueError, "a declaration must bind at least one check"));

	for (i = 0; i < checks->len; i++) {
		if (SP_VEC_AT(struct declared_check, checks, i)->spec->required)
			any_required = true;
	}

	if (!any_required)
		return static_cast<struct task_contract_declaration*>(sp_raise(&ValueError,
				"a declaration must include at least one required check"));

	self = SP_NEW(struct task_contract_declaration);
	self->contract_id = contract_id;
	self->checks = sp_vec_copy(checks);

	return self;
}

/**
 * @brief The pure contract this declaration executes: same ids, scopes and required flags.
 *
 * @param self  Declaration.
 * @return The contract; NULL with a pending error raised by the contract's own validation.
 * @exception ValueError when the contract refuses the declaration.
 */

struct task_contract *task_contract_declaration_to_contract(
	const struct task_contract_declaration *self)
{
	struct sp_vec *specs = sp_vec_new();
	size_t i;

	for (i = 0; i < self->checks->len; i++)
		sp_vec_push(specs, SP_VEC_AT(struct declared_check, self->checks, i)->spec);

	return task_contract_new(self->contract_id, specs);
}

/**
 * @brief The bound commands, in declaration order.
 *
 * @param self  Declaration.
 * @return A list of two-item lists [check_id, command].
 */

sp_val *task_contract_declaration_commands(const struct task_contract_declaration *self)
{
	sp_val *commands = spv_list();
	size_t i;

	for (i = 0; i < self->checks->len; i++) {
		const struct declared_check *declared =
			SP_VEC_AT(struct declared_check, self->checks, i);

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

struct contract_runner *contract_runner_new(struct task_contract_declaration *declaration,
					    task_contract_runner_check_runner_fn runner,
					    void *runner_ctx,
					    task_contract_runner_generation_fn generation,
					    void *generation_ctx,
					    task_contract_runner_source_epoch_fn source_epoch,
					    void *source_epoch_ctx)
{
	struct contract_runner *self = SP_NEW(struct contract_runner);

	self->_declaration = declaration;
	self->_runner = runner;
	self->_runner_ctx = runner_ctx;
	self->_generation = generation;
	self->_generation_ctx = generation_ctx;
	self->_source_epoch = source_epoch;
	self->_source_epoch_ctx = source_epoch_ctx;
	self->_cache_key = NULL;
	self->_cache = sp_map_new();

	return self;
}

/**
 * @brief The declaration this runner executes.
 *
 * @param self  Runner.
 * @return The declaration given at construction.
 */

struct task_contract_declaration *contract_runner_declaration(const struct contract_runner *self)
{
	return self->_declaration;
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

static int current_generation(struct contract_runner *self, int64_t *out)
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

static sp_val *current_key(struct contract_runner *self)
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

static struct task_contract_observation *run_check(struct contract_runner *self,
						   const struct declared_check *declared,
						   int64_t before_generation)
{
	const char *check_id = declared->spec->check_id;
	struct check_run *result;
	char *reason;

	if (!self->_runner)
		return task_contract_observation_new(check_id, NULL, before_generation,
						     "no check runner is available");

	result = self->_runner(self->_runner_ctx, declared->command);
	if (!result && sp_err()) {
		if (!sp_err_is(&Exception))
			return NULL;

		reason = sp_fmt("check runner raised %s", sp_err_type()->name);
		sp_err_clear();

		return task_contract_observation_new(check_id, NULL, before_generation, reason);
	}

	if (!result)
		return static_cast<struct task_contract_observation*>(sp_raise(&TypeError, "check runner for %s must return CheckRun, got NoneType",
				sp_repr(check_id)));

	return task_contract_observation_new(check_id, result->exit_code, before_generation,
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

static struct sp_vec *collect(struct contract_runner *self, bool *mixed)
{
	struct sp_map *observations = sp_map_new();
	sp_val *key, *after;
	size_t i;

	*mixed = false;
	key = current_key(self);
	if (!key)
		return NULL;

	if (self->_cache_key && spv_eq(self->_cache_key, key))
		return sp_map_values(self->_cache);

	self->_cache_key = NULL;
	self->_cache = sp_map_new();

	for (i = 0; i < self->_declaration->checks->len; i++) {
		const struct declared_check *declared =
			SP_VEC_AT(struct declared_check, self->_declaration->checks, i);
		struct task_contract_observation *result;

		result = run_check(self, declared, spv_as_int(spv_at(key, 0), 0));
		if (!result)
			return NULL;

		after = current_key(self);
		if (!after)
			return NULL;

		if (!spv_eq(after, key)) {
			*mixed = true;

			return sp_vec_new();
		}

		sp_map_set(observations, declared->spec->check_id, result);
	}

	self->_cache_key = key;
	self->_cache = sp_map_copy(observations);

	return sp_map_values(observations);
}

/**
 * @brief Every check blocked at the current generation, for a run that moved the tree.
 *
 * @param self  Runner.
 * @return The observations; NULL with a pending error.
 */

static struct sp_vec *mixed_observations(struct contract_runner *self)
{
	struct sp_vec *observations = sp_vec_new();
	int64_t generation;
	size_t i;

	if (current_generation(self, &generation) < 0)
		return NULL;

	for (i = 0; i < self->_declaration->checks->len; i++) {
		const struct declared_check *declared =
			SP_VEC_AT(struct declared_check, self->_declaration->checks, i);
		struct task_contract_observation *observation;

		observation = task_contract_observation_new(
			declared->spec->check_id, NULL, generation,
			"the tree changed while the contract checks ran");
		if (!observation)
			return NULL;

		sp_vec_push(observations, observation);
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
 * @param self  Runner.
 * @return The observations (struct task_contract_observation *), in declaration
 *         order; NULL with a pending error.
 * @exception TypeError when a generation source or the check runner returns
 *            something of the wrong kind.
 * @exception ValueError when a generation is negative.
 */

struct sp_vec *contract_runner_run(struct contract_runner *self)
{
	struct sp_vec *observations;
	bool mixed;

	observations = collect(self, &mixed);
	if (!observations)
		return NULL;

	return mixed ? mixed_observations(self) : observations;
}

/**
 * @brief Runs or reuses the checks and reduces them against the current generation.
 *
 * @param self  Runner.
 * @return The evaluation; NULL with a pending error.
 * @exception TypeError as contract_runner_run().
 * @exception ValueError as contract_runner_run().
 */

struct contract_evaluation *contract_runner_evaluate(struct contract_runner *self)
{
	struct sp_vec *observations;
	struct task_contract *contract;
	int64_t generation;
	bool mixed;

	observations = collect(self, &mixed);
	if (!observations)
		return NULL;

	if (current_generation(self, &generation) < 0)
		return NULL;

	if (mixed) {
		observations = mixed_observations(self);
		if (!observations)
			return NULL;
	}

	contract = task_contract_declaration_to_contract(self->_declaration);
	if (!contract)
		return NULL;

	return task_contract_evaluate(contract, observations, generation);
}
