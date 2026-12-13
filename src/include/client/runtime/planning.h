/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Deterministic planning policy and grounded working-state plan operations.
 */

#ifndef RUNTIME_PLANNING_H
#define RUNTIME_PLANNING_H

#include <common/sp.h>
#include <client/task/working_state.h>

struct agent_context;

/** Largest plan planning_service_create() accepts when the caller has no preference. */

#define PLANNING_DEFAULT_MAXIMUM_STEPS 8

/**
 * @brief Whether a task gets a plan, and why.
 */

struct planning_decision {
	bool should_plan;
	const char *reason;
};

/**
 * @brief Decides without a model whether a task needs a plan.
 */

struct planning_policy;

/**
 * @brief Creates the planning policy.
 *
 * @return The policy; it holds no state.
 */

struct planning_policy *planning_policy_new(void);

/**
 * @brief Decides whether an objective calls for a plan.
 *
 * Exploration, several acceptance criteria or wording that announces ordered
 * multi-step work trigger a plan; naming a file does not.
 *
 * @param self                  Policy.
 * @param objective             Text of the request.
 * @param acceptance_criteria   Criteria of the task; NULL means none.
 * @param exploration_required  Whether an exploration runs first.
 * @param known_files           Files already identified; NULL means none.
 * @return The decision.
 */

struct planning_decision *planning_policy_decide(const struct planning_policy *self,
						 const char *objective,
						 const struct sp_strv *acceptance_criteria,
						 bool exploration_required,
						 const struct sp_strv *known_files);

/**
 * @brief One step of a plan before it is recorded in the working state.
 */

struct plan_step_definition {
	const char *step_id;
	const char *objective;
	struct sp_strv *dependencies;		/**< Identifiers of earlier steps. */
	struct sp_strv *completion_criteria;
	bool requires_evidence;
};

/**
 * @brief Creates a plan step definition.
 *
 * @param step_id              Identifier, unique in the plan.
 * @param objective            What the step achieves.
 * @param dependencies         Steps that must close first; NULL means none.
 * @param completion_criteria  What closes the step; NULL means none.
 * @param requires_evidence    Whether closing it needs evidence; callers
 *                             without a preference pass true.
 * @return The definition.
 */

struct plan_step_definition *plan_step_definition_new(const char *step_id, const char *objective,
						      const struct sp_strv *dependencies,
						      const struct sp_strv *completion_criteria,
						      bool requires_evidence);

/**
 * @brief Outcome of a planning call.
 */

struct plan_creation_result {
	bool created;
	struct sp_vec *steps;	/**< struct plan_step_definition *; empty unless created. */
	const char *error;	/**< NULL when created. */
};

/**
 * @brief Plans with the configured model backend in a call that exposes no tool.
 */

struct planning_service;

/**
 * @brief Creates the planning service.
 *
 * @return The service; it holds no state.
 */

struct planning_service *planning_service_new(void);

/**
 * @brief Asks the model for a plan and records it when it validates whole.
 *
 * The call is charged to the context's budget before it is made, traced, and
 * persisted as a session event. Budget exhaustion, a model failure and a
 * malformed plan are reported in the result, never raised.
 *
 * @param self           Service.
 * @param context        Runtime context of the task.
 * @param maximum_steps  Largest plan accepted; see PLANNING_DEFAULT_MAXIMUM_STEPS.
 * @return The result; NULL with a pending error when tracing or persisting
 *         the plan fails.
 */

struct plan_creation_result *planning_service_create(struct planning_service *self,
						     struct agent_context *context,
						     int64_t maximum_steps);

/**
 * @brief Validates the whole plan, then records it; never half of it.
 *
 * A dependency is accepted only when it names a step defined earlier, which
 * also rules out cycles.
 *
 * @param context  Runtime context of the task.
 * @param steps    struct plan_step_definition * items, in order.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when an identifier is blank or repeated, a dependency
 *            does not refer to an earlier step, or a completion criterion is
 *            blank.
 */

int planning_service_apply(struct agent_context *context, const struct sp_vec *steps);

/**
 * @brief Marks a plan step active.
 *
 * @param context  Runtime context of the task.
 * @param step_id  Step to start.
 * @return 0, or -1 with the pending error of the state event.
 */

int planning_service_start_step(struct agent_context *context, const char *step_id);

/**
 * @brief Marks a plan step completed, with the actions that prove it.
 *
 * @param context   Runtime context of the task.
 * @param step_id   Step to close.
 * @param evidence  Action identifiers; NULL means none.
 * @return 0, or -1 with the pending error of the state event.
 */

int planning_service_complete_step(struct agent_context *context, const char *step_id,
				   const struct sp_strv *evidence);

/**
 * @brief Rewrites a plan step and traces the revision.
 *
 * @param context    Runtime context of the task.
 * @param step_id    Step to revise.
 * @param objective  New description of the step.
 * @param reason     Why it changes.
 * @param status     Status after the revision; callers without a preference
 *                   pass PLAN_STEP_STATUS_PENDING.
 * @return 0, or -1 with the pending error of the state event.
 */

int planning_service_revise_step(struct agent_context *context, const char *step_id,
				 const char *objective, const char *reason,
				 enum plan_step_status status);

/**
 * @brief Activates the first pending step whose dependencies are all closed.
 *
 * A skipped dependency counts as closed.
 *
 * @param context  Runtime context of the task.
 * @return The identifier of the step started; NULL when none is ready, or
 *         with a pending error when the state event fails.
 */

const char *planning_service_start_next(struct agent_context *context);

/**
 * @brief Closes the active step if this evidence is the kind that step called for.
 *
 * The step's own wording decides what completes it. When it closes, the next
 * ready step is started.
 *
 * @param context        Runtime context of the task.
 * @param evidence_kind  "exploration", "mutation", "verification" or "review".
 * @param evidence       Action identifiers proving the step; NULL means none.
 * @return true when the active step was closed; false otherwise, with a
 *         pending error on failure.
 * @exception KeyError when the evidence kind is not one of the four.
 */

bool planning_service_advance(struct agent_context *context, const char *evidence_kind,
			      const struct sp_strv *evidence);

#endif
