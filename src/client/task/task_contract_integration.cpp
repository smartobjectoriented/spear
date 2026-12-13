/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Opt-in task contract integration: binds a declared contract to a turn's
 * context and reports its evaluation. Scoped evidence is not generic proof.
 */

#include <client/task/task_contract_integration.h>

#include <common/sp_hash.h>
#include <client/agent/integration/agent_context.h>
#include <client/evidence/agent_recording.h>
#include <client/evidence/project_build.h>
#include <client/evidence/task_contract.h>
#include <client/evidence/verification.h>
#include <client/state/tracing.h>
#include <client/task/working_state.h>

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
	task_contract_runner_check_runner_fn executor, void *executor_ctx)
{
	struct contract_integration *self = SP_NEW(struct contract_integration);

	self->declaration = declaration;
	self->executor = executor;
	self->executor_ctx = executor_ctx;

	return self;
}

/**
 * @brief The context's working state mutation generation, read at each use.
 *
 * @param ctx  The struct agent_context.
 * @return The generation as an int value.
 */

static sp_val *context_generation(void *ctx)
{
	struct agent_context *context = static_cast<struct agent_context*>(ctx);

	return spv_int(context->working_state->mutation_generation);
}

/**
 * @brief The context's core source epoch, read at each use.
 *
 * @param ctx  The struct agent_context.
 * @return The epoch; NULL for none.
 */

static sp_val *context_source_epoch(void *ctx)
{
	struct agent_context *context = static_cast<struct agent_context*>(ctx);

	return context->core_source_epoch;
}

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
							 struct agent_context *context)
{
	return contract_runner_new(self->declaration, self->executor, self->executor_ctx,
				   context_generation, context, context_source_epoch, context);
}

/**
 * @brief The context's current tree key.
 *
 * @param context  Turn to read.
 * @return The list [mutation generation, core source epoch]; compare with spv_eq().
 */

sp_val *task_contract_integration_tree_key(struct agent_context *context)
{
	return spv_list_of(2, spv_int(context->working_state->mutation_generation),
			   context->core_source_epoch);
}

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
	task_contract_runner_check_runner_fn executor, void *executor_ctx)
{
	if (context->contract_integration) {
		sp_raise(&ValueError, "task contract is already bound");

		return -1;
	}

	context->contract_integration = contract_integration_new(declaration, executor,
								 executor_ctx);
	context->contract_runner =
		contract_integration_make_runner(context->contract_integration, context);

	return 0;
}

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
							     const char *command)
{
	const char *core = context->execution_core ? context->execution_core : "coding";

	if (!context->contract_integration || !sp_streq(core, "coding"))
		return false;

	return context->project_commands &&
	       sp_streq(project_commands_origin(context->project_commands, command), "probed");
}

/**
 * @brief Evaluates the bound contract at the current tree state.
 *
 * @param context  Turn to evaluate.
 * @return The evaluation, or NULL when no contract is bound; test sp_err().
 * @exception TypeError as contract_runner_evaluate().
 * @exception ValueError as contract_runner_evaluate().
 */

struct contract_evaluation *task_contract_integration_run_contract_checks(
	struct agent_context *context)
{
	struct contract_integration *integration = context->contract_integration;

	if (!integration)
		return NULL;

	if (!context->contract_runner)
		context->contract_runner = contract_integration_make_runner(integration, context);

	return contract_runner_evaluate(context->contract_runner);
}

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
	struct agent_context *context)
{
	struct contract_evaluation *evaluation;
	sp_val *before;

	if (!context->contract_integration)
		return NULL;

	before = task_contract_integration_tree_key(context);
	evaluation = task_contract_integration_run_contract_checks(context);
	if (!evaluation)
		return NULL;

	context->contract_evaluation = evaluation;
	context->contract_evaluation_key =
		spv_eq(task_contract_integration_tree_key(context), before) ? before : NULL;

	return evaluation;
}

/**
 * @brief Whether the bound contract forbids reporting the turn complete.
 *
 * @param context     Turn to judge; NULL never prevents completion.
 * @param evaluation  Latest evaluation; NULL counts as not verified.
 * @return True when a contract is bound and is not verified for the current tree.
 */

bool task_contract_integration_contract_prevents_completion(
	struct agent_context *context, const struct contract_evaluation *evaluation)
{
	if (!context || !context->contract_integration)
		return false;

	if (!evaluation || evaluation->outcome != CONTRACT_OUTCOME_VERIFIED)
		return true;

	return !context->contract_evaluation_key ||
	       !spv_eq(context->contract_evaluation_key,
		       task_contract_integration_tree_key(context));
}

/**
 * @brief The contract's record appended to the turn's answer.
 *
 * @param evaluation  Evaluation to report; may be NULL.
 * @return One line per check and a closing statement, or "" without evaluation.
 */

const char *task_contract_integration_contract_note(const struct contract_evaluation *evaluation)
{
	struct sp_strv *lines;
	size_t i;

	if (!evaluation)
		return "";

	lines = sp_strv_of("", "", NULL);
	sp_strv_push(lines, sp_cat("TASK CONTRACT \xE2\x80\x94 ",
				   sp_upper(contract_outcome_str(evaluation->outcome)), NULL));

	for (i = 0; i < evaluation->results->len; i++) {
		const struct check_result *result =
			SP_VEC_AT(struct check_result, evaluation->results, i);

		sp_strv_push(lines, sp_fmt("- %s [%s] \xE2\x80\x94 %s | scope: %s | %s",
					   result->check_id,
					   result->required ? "required" : "optional",
					   sp_upper(check_status_str(result->status)),
					   sp_cpslice(result->scope, 0, 160),
					   sp_cpslice(result->detail, 0, 160)));
	}

	if (evaluation->outcome == CONTRACT_OUTCOME_VERIFIED)
		sp_strv_push(lines, "All required checks passed within the declared scope; "
				    "this does not establish broader project correctness.");
	else if (evaluation->outcome == CONTRACT_OUTCOME_BLOCKED_EXTERNAL)
		sp_strv_push(lines, "All required checks passed; an optional check could not run. "
				    "Broader verification remains incomplete.");
	else if (evaluation->outcome == CONTRACT_OUTCOME_FAILED)
		sp_strv_push(lines, "One or more checks failed. The contract is not satisfied.");
	else
		sp_strv_push(lines, "Current required evidence is incomplete or stale.");

	return sp_join("\n", lines);
}

/**
 * @brief The notice appended to an answer whose contract is not verified.
 *
 * @param context  Turn being finalised.
 * @return The notice, or "" when completion is not prevented.
 */

const char *task_contract_integration_contract_blocks_finalization(struct agent_context *context)
{
	if (!task_contract_integration_contract_prevents_completion(context,
								    context->contract_evaluation))
		return "";

	return "\n\nCONTRACT NOT VERIFIED \xE2\x80\x94 completion/checkpoint verification is "
	       "blocked.";
}

/**
 * @brief Whether two observations hold the same values.
 *
 * @param a  An observation; may be NULL.
 * @param b  An observation; may be NULL.
 * @return True when both are NULL or every field matches.
 */

static bool observation_eq(const struct task_contract_observation *a,
			   const struct task_contract_observation *b)
{
	if (!a || !b)
		return a == b;

	return sp_streq(a->check_id, b->check_id) && spv_eq(a->exit_code, b->exit_code) &&
	       a->generation == b->generation && sp_streq(a->blocked_reason, b->blocked_reason);
}

/**
 * @brief Whether two evaluations hold the same values, result by result.
 *
 * @param a  An evaluation.
 * @param b  An evaluation.
 * @return True when the outcome and every result match.
 */

static bool evaluation_eq(const struct contract_evaluation *a, const struct contract_evaluation *b)
{
	size_t i;

	if (a == b)
		return true;

	if (!a || !b || a->outcome != b->outcome || a->results->len != b->results->len)
		return false;

	for (i = 0; i < a->results->len; i++) {
		const struct check_result *x = SP_VEC_AT(struct check_result, a->results, i);
		const struct check_result *y = SP_VEC_AT(struct check_result, b->results, i);

		if (!sp_streq(x->check_id, y->check_id) || x->required != y->required ||
		    !sp_streq(x->scope, y->scope) || x->status != y->status ||
		    !sp_streq(x->detail, y->detail) ||
		    !observation_eq(x->observation, y->observation))
			return false;
	}

	return true;
}

/**
 * @brief Whether this exact key and evaluation were already recorded.
 *
 * @param context     Turn to read.
 * @param key         Tree key of the evaluation.
 * @param evaluation  Evaluation about to be recorded.
 * @return True when the context's recorded pair equals [key, evaluation].
 */

static bool already_recorded(const struct agent_context *context, const sp_val *key,
			     const struct contract_evaluation *evaluation)
{
	const sp_val *recorded = context->contract_recorded_evaluation;

	if (!recorded)
		return false;

	return spv_eq(spv_at(recorded, 0), key) &&
	       evaluation_eq(static_cast<const struct contract_evaluation*>(spv_as_ptr(spv_at(recorded, 1))), evaluation);
}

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
							   struct contract_evaluation *evaluation)
{
	sp_val *key = context->contract_evaluation_key;
	int64_t generation;
	size_t i;

	if (context->working_state->terminal_status != TERMINAL_STATUS_RUNNING)
		return 0;

	if (!key || !spv_eq(key, task_contract_integration_tree_key(context)))
		return 0;

	if (already_recorded(context, key, evaluation))
		return 0;

	generation = spv_as_int(spv_at(key, 0), 0);

	for (i = 0; i < evaluation->results->len; i++) {
		const struct check_result *result =
			SP_VEC_AT(struct check_result, evaluation->results, i);
		enum verification_outcome outcome = VERIFICATION_OUTCOME_NOT_RUN;
		struct verification_evidence *evidence;

		if (result->status == CHECK_STATUS_VERIFIED)
			outcome = VERIFICATION_OUTCOME_PASSED;
		else if (result->status == CHECK_STATUS_FAILED)
			outcome = VERIFICATION_OUTCOME_FAILED;

		evidence = verification_evidence_new(sp_cat("contract_", sp_uuid4_hex(), NULL),
						     VERIFICATION_CATEGORY_UNKNOWN,
						     VERIFICATION_COVERAGE_NONE,
						     outcome != VERIFICATION_OUTCOME_NOT_RUN, outcome,
						     generation);
		evidence->action_id = tracing_new_action_id("contract_check");
		evidence->summary = sp_fmt("%s: %s | %s", result->check_id,
					   check_status_str(result->status),
					   sp_cpslice(result->scope, 0, 160));

		if (recording_mixin_record_verification(context, evidence) < 0)
			return -1;

		if (context->observer && context->observer->notice)
			context->observer->notice(
				context->observer->self, "task_contract_check",
				spv_dict_of("check_id", spv_str(result->check_id),
					    "required", spv_bool(result->required),
					    "status", spv_str(check_status_str(result->status)),
					    "generation", spv_at(key, 0),
					    "source_epoch", spv_at(key, 1), NULL));
	}

	context->contract_recorded_evaluation =
		spv_list_of(2, key, spv_ptr(evaluation, "contract_evaluation"));

	return 0;
}
