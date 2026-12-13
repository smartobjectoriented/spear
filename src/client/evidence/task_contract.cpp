/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Task-scoped verification contract over recorded tool evidence.
 *
 * The contract is declared before execution and evaluated only from recorded
 * observations: a scoped success stays scoped, stale evidence never passes,
 * and missing is unverified, not passed.
 */

#include <client/evidence/task_contract.h>

/**
 * @brief Gives the stored spelling of a check status.
 *
 * @param status  The status.
 * @return "verified", "unverified", "stale", "failed" or "blocked".
 */

const char *check_status_str(enum check_status status)
{
	switch (status) {
	case CHECK_STATUS_VERIFIED:
		return "verified";
	case CHECK_STATUS_UNVERIFIED:
		return "unverified";
	case CHECK_STATUS_STALE:
		return "stale";
	case CHECK_STATUS_FAILED:
		return "failed";
	case CHECK_STATUS_BLOCKED:
		return "blocked";
	}

	return "";
}

/**
 * @brief Gives the stored spelling of a contract outcome.
 *
 * @param outcome  The outcome.
 * @return "verified", "unverified", "failed" or "blocked_external".
 */

const char *contract_outcome_str(enum contract_outcome outcome)
{
	switch (outcome) {
	case CONTRACT_OUTCOME_VERIFIED:
		return "verified";
	case CONTRACT_OUTCOME_UNVERIFIED:
		return "unverified";
	case CONTRACT_OUTCOME_FAILED:
		return "failed";
	case CONTRACT_OUTCOME_BLOCKED_EXTERNAL:
		return "blocked_external";
	}

	return "";
}

/**
 * @brief Declares one check.
 *
 * @param check_id  Identifier of the check.
 * @param required  Whether the contract cannot be verified without it.
 * @param scope     What the check covers.
 * @return The check; NULL with a pending error on failure.
 * @exception ValueError when `check_id` or `scope` is empty or blank.
 */

struct check_spec *check_spec_new(const char *check_id, bool required, const char *scope)
{
	struct check_spec *self;

	if (sp_empty(sp_strip(check_id)))
		return static_cast<struct check_spec*>(sp_raise(&ValueError, "check_id must be a non-empty string"));

	if (sp_empty(sp_strip(scope)))
		return static_cast<struct check_spec*>(sp_raise(&ValueError, "scope must be a non-empty string"));

	self = SP_NEW(struct check_spec);
	self->check_id = check_id;
	self->required = required;
	self->scope = scope;

	return self;
}

/**
 * @brief Gives the type name a value of the wrong kind is reported under.
 *
 * @param value  The value.
 * @return "bool", "float", "str", "list", "dict" or "object".
 */

static const char *kind_name(const sp_val *value)
{
	switch (spv_kind(value)) {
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
	case SPV_NONE:
		return "NoneType";
	case SPV_PTR:
		break;
	}

	return "object";
}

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

struct task_contract_observation *task_contract_observation_new(const char *check_id,
								sp_val *exit_code,
								int64_t generation,
								const char *blocked_reason)
{
	struct task_contract_observation *self;

	/*
	 * A float, string or bool exit code is a caller bug, not a recorded
	 * status; none may silently pass as exit 0, 1, or anything else.
	 */

	if (exit_code && !spv_is_none(exit_code) && !spv_is_int(exit_code))
		return static_cast<struct task_contract_observation*>(sp_raise(&TypeError, "exit_code must be a real int or None, not %s",
				kind_name(exit_code)));

	if (generation < 0)
		return static_cast<struct task_contract_observation*>(sp_raise(&ValueError, "generation must be non-negative"));

	self = SP_NEW(struct task_contract_observation);
	self->check_id = check_id;
	self->exit_code = spv_is_none(exit_code) ? NULL : exit_code;
	self->generation = generation;
	self->blocked_reason = blocked_reason;

	return self;
}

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

struct check_result *check_result_new(const char *check_id, bool required, const char *scope,
				      enum check_status status, const char *detail,
				      struct task_contract_observation *observation)
{
	struct check_result *self = SP_NEW(struct check_result);

	self->check_id = check_id;
	self->required = required;
	self->scope = scope;
	self->status = status;
	self->detail = detail;
	self->observation = observation;

	return self;
}

/**
 * @brief Creates an evaluation.
 *
 * @param outcome  The whole-contract outcome.
 * @param results  The per-check results (struct check_result *).
 * @return The evaluation.
 */

struct contract_evaluation *contract_evaluation_new(enum contract_outcome outcome,
						    struct sp_vec *results)
{
	struct contract_evaluation *self = SP_NEW(struct contract_evaluation);

	self->outcome = outcome;
	self->results = results ? results : sp_vec_new();

	return self;
}

/**
 * @brief Gives the results of an evaluation that have a status.
 *
 * @param self           The evaluation.
 * @param status         The status kept.
 * @param optional_only  Keep only the results of optional checks.
 * @return The results (struct check_result *), in declaration order.
 */

static struct sp_vec *with_status(const struct contract_evaluation *self,
				  enum check_status status, bool optional_only)
{
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; i < self->results->len; i++) {
		struct check_result *result = static_cast<struct check_result*>(self->results->items[i]);

		if (result->status == status && !(optional_only && result->required))
			sp_vec_push(found, result);
	}

	return found;
}

/**
 * @brief Gives the checks that ran and failed.
 *
 * @param self  The evaluation.
 * @return The results (struct check_result *) of status CHECK_STATUS_FAILED.
 */

struct sp_vec *contract_evaluation_failed(const struct contract_evaluation *self)
{
	return with_status(self, CHECK_STATUS_FAILED, false);
}

/**
 * @brief Gives the checks whose evidence predates the current tree.
 *
 * @param self  The evaluation.
 * @return The results (struct check_result *) of status CHECK_STATUS_STALE.
 */

struct sp_vec *contract_evaluation_stale(const struct contract_evaluation *self)
{
	return with_status(self, CHECK_STATUS_STALE, false);
}

/**
 * @brief Gives the checks with no usable evidence.
 *
 * @param self  The evaluation.
 * @return The results (struct check_result *) of status CHECK_STATUS_UNVERIFIED.
 */

struct sp_vec *contract_evaluation_unverified(const struct contract_evaluation *self)
{
	return with_status(self, CHECK_STATUS_UNVERIFIED, false);
}

/**
 * @brief Gives the optional checks that could not be attempted.
 *
 * @param self  The evaluation.
 * @return The results (struct check_result *) of status CHECK_STATUS_BLOCKED
 *         that are not required.
 */

struct sp_vec *contract_evaluation_blocked_optional(const struct contract_evaluation *self)
{
	return with_status(self, CHECK_STATUS_BLOCKED, true);
}

/**
 * @brief Gives the checks that passed on the current tree.
 *
 * @param self  The evaluation.
 * @return The results (struct check_result *) of status CHECK_STATUS_VERIFIED.
 */

struct sp_vec *contract_evaluation_verified(const struct contract_evaluation *self)
{
	return with_status(self, CHECK_STATUS_VERIFIED, false);
}

/**
 * @brief Declares a contract.
 *
 * The checks are copied, so a later change of the caller's vector cannot
 * change the contract. A contract whose everything is optional can never be
 * failed by missing evidence, hence the required check.
 *
 * @param contract_id  Identifier of the contract.
 * @param checks       The declared checks (struct check_spec *).
 * @return The contract; NULL with a pending error on failure.
 * @exception ValueError when `contract_id` is empty or blank, when a check id
 *            is declared twice, when there is no check, or when none of them
 *            is required.
 */

struct task_contract *task_contract_new(const char *contract_id, const struct sp_vec *checks)
{
	struct sp_set *seen = sp_set_new();
	struct task_contract *self;
	bool any_required = false;
	struct sp_vec *frozen;
	size_t i;

	if (sp_empty(sp_strip(contract_id)))
		return static_cast<struct task_contract*>(sp_raise(&ValueError, "contract_id must be a non-empty string"));

	/*
	 * A copy, so a caller's later change to the vector they passed cannot
	 * change a frozen contract.
	 */

	frozen = checks ? sp_vec_copy(checks) : sp_vec_new();

	for (i = 0; i < frozen->len; i++) {
		const struct check_spec *spec = static_cast<const struct check_spec*>(frozen->items[i]);

		if (sp_set_has(seen, spec->check_id))
			return static_cast<struct task_contract*>(sp_raise(&ValueError, "duplicate check id: %s", sp_repr(spec->check_id)));

		sp_set_add(seen, spec->check_id);
		any_required = any_required || spec->required;
	}

	if (!frozen->len)
		return static_cast<struct task_contract*>(sp_raise(&ValueError, "a contract must declare at least one check"));

	if (!any_required)
		return static_cast<struct task_contract*>(sp_raise(&ValueError, "a contract must declare at least one required check"));

	self = SP_NEW(struct task_contract);
	self->contract_id = contract_id;
	self->checks = frozen;

	return self;
}

/**
 * @brief Gives the checks of a contract that are, or are not, required.
 *
 * @param self      The contract.
 * @param required  Which kind to keep.
 * @return The checks (struct check_spec *), in declaration order.
 */

static struct sp_vec *checks_where(const struct task_contract *self, bool required)
{
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; i < self->checks->len; i++) {
		struct check_spec *spec = static_cast<struct check_spec*>(self->checks->items[i]);

		if (spec->required == required)
			sp_vec_push(found, spec);
	}

	return found;
}

/**
 * @brief Gives the checks the contract cannot be verified without.
 *
 * @param self  The contract.
 * @return The required checks (struct check_spec *), in declaration order.
 */

struct sp_vec *task_contract_required_checks(const struct task_contract *self)
{
	return checks_where(self, true);
}

/**
 * @brief Gives the checks that only inform.
 *
 * @param self  The contract.
 * @return The optional checks (struct check_spec *), in declaration order.
 */

struct sp_vec *task_contract_optional_checks(const struct task_contract *self)
{
	return checks_where(self, false);
}

/**
 * @brief Gives the declaration of one check.
 *
 * @param self      The contract.
 * @param check_id  Identifier of the check.
 * @return The check; NULL with a pending error when it is not declared.
 * @exception KeyError when the contract declares no such check.
 */

struct check_spec *task_contract_spec_for(const struct task_contract *self, const char *check_id)
{
	size_t i;

	for (i = 0; i < self->checks->len; i++) {
		struct check_spec *spec = static_cast<struct check_spec*>(self->checks->items[i]);

		if (sp_streq(spec->check_id, check_id))
			return spec;
	}

	return static_cast<struct check_spec*>(sp_raise(&KeyError, "%s", sp_repr(check_id)));
}

/**
 * @brief Reduces the per-check results to the whole contract's outcome.
 *
 * @param results  The results (struct check_result *).
 * @return The outcome.
 */

static enum contract_outcome decide(const struct sp_vec *results)
{
	bool failed = false, stale_required = false, blocked_required = false;
	bool unverified_required = false, stale = false, blocked_optional = false;
	size_t i;

	for (i = 0; i < results->len; i++) {
		const struct check_result *r = static_cast<const struct check_result*>(results->items[i]);

		failed = failed || r->status == CHECK_STATUS_FAILED;
		stale = stale || r->status == CHECK_STATUS_STALE;

		if (r->required) {
			stale_required = stale_required || r->status == CHECK_STATUS_STALE;
			blocked_required = blocked_required || r->status == CHECK_STATUS_BLOCKED;
			unverified_required = unverified_required ||
					      r->status == CHECK_STATUS_UNVERIFIED;
		} else {
			blocked_optional = blocked_optional || r->status == CHECK_STATUS_BLOCKED;
		}
	}

	/*
	 * An optional check that actually ran and failed is real evidence of
	 * failure, not a waiver: the contract is not verified.
	 */

	if (failed)
		return CONTRACT_OUTCOME_FAILED;

	if (stale_required)
		return CONTRACT_OUTCOME_UNVERIFIED;

	/*
	 * A required check that could not be attempted is unverified: a blocker
	 * is not a pass, and it is not a failure of the task either.
	 */

	if (blocked_required)
		return CONTRACT_OUTCOME_UNVERIFIED;

	if (unverified_required)
		return CONTRACT_OUTCOME_UNVERIFIED;

	/*
	 * A stale optional check is missing current evidence: it is not
	 * "verified" either, so the whole contract is held at unverified.
	 */

	if (stale)
		return CONTRACT_OUTCOME_UNVERIFIED;

	if (blocked_optional)
		return CONTRACT_OUTCOME_BLOCKED_EXTERNAL;

	return CONTRACT_OUTCOME_VERIFIED;
}

/**
 * @brief Reduces recorded observations to per-check results.
 *
 * Only the latest observation per check id counts. An observation older than
 * `current_generation` is stale: the tree moved after the evidence was taken,
 * so it can neither pass nor fail the current state, a blocked observation
 * included. A blocked observation is recorded as blocked, never as verified.
 *
 * @param self                The contract.
 * @param observations        The recorded observations
 *                            (struct task_contract_observation *); NULL reads as none.
 * @param current_generation  Mutation generation of the tree now.
 * @return The evaluation; NULL with a pending error on failure.
 * @exception ValueError when `current_generation` is negative, or when an
 *            observation is from a later generation.
 */

struct contract_evaluation *task_contract_evaluate(const struct task_contract *self,
						   const struct sp_vec *observations,
						   int64_t current_generation)
{
	struct sp_map *latest = sp_map_new(); /* check id -> struct task_contract_observation * */
	struct sp_vec *results = sp_vec_new();
	size_t i;

	if (current_generation < 0)
		return static_cast<struct contract_evaluation*>(sp_raise(&ValueError,
				"current_generation must be a non-negative real int, got %lld",
				(long long)current_generation));

	for (i = 0; observations && i < observations->len; i++) {
		struct task_contract_observation *obs = static_cast<struct task_contract_observation*>(observations->items[i]);
		struct task_contract_observation *current;

		if (obs->generation > current_generation)
			return static_cast<struct contract_evaluation*>(sp_raise(&ValueError,
					"observation for %s is from the future: generation %lld > "
					"current %lld",
					sp_repr(obs->check_id), (long long)obs->generation,
					(long long)current_generation));

		current = static_cast<struct task_contract_observation*>(sp_map_get(latest, obs->check_id));

		if (!current || obs->generation >= current->generation)
			sp_map_set(latest, obs->check_id, obs);
	}

	for (i = 0; i < self->checks->len; i++) {
		const struct check_spec *spec = static_cast<const struct check_spec*>(self->checks->items[i]);
		struct task_contract_observation *obs = static_cast<struct task_contract_observation*>(sp_map_get(latest, spec->check_id));
		enum check_status status;
		const char *detail;

		if (!obs) {
			sp_vec_push(results, check_result_new(spec->check_id, spec->required,
							      spec->scope, CHECK_STATUS_UNVERIFIED,
							      "no recorded observation", NULL));
			continue;
		}

		/*
		 * Staleness is judged before anything else: evidence older than
		 * the current tree says nothing about the current tree, not even
		 * that the check was blocked.
		 */

		if (obs->generation < current_generation) {
			status = CHECK_STATUS_STALE;
			detail = sp_fmt("observation at generation %lld, tree at generation %lld",
					(long long)obs->generation, (long long)current_generation);
		} else if (!sp_empty(obs->blocked_reason)) {
			status = CHECK_STATUS_BLOCKED;
			detail = obs->blocked_reason;
		} else if (!obs->exit_code) {
			status = CHECK_STATUS_UNVERIFIED;
			detail = "observation recorded no exit status";
		} else {
			int64_t code = spv_as_int(obs->exit_code, 0);

			status = code == 0 ? CHECK_STATUS_VERIFIED : CHECK_STATUS_FAILED;
			detail = sp_fmt("exit %lld at generation %lld", (long long)code,
					(long long)obs->generation);
		}

		sp_vec_push(results, check_result_new(spec->check_id, spec->required, spec->scope,
						      status, detail, obs));
	}

	return contract_evaluation_new(decide(results), results);
}
