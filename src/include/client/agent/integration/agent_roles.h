/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Small provider-neutral role policies for specialized agent contexts.
 */

#ifndef AGENT_INTEGRATION_AGENT_ROLES_H
#define AGENT_INTEGRATION_AGENT_ROLES_H

#include <common/sp.h>

struct tool_registry;

/**
 * @brief The role an agent context runs under.
 */

enum agent_role {
	AGENT_ROLE_MAIN,
	AGENT_ROLE_EXPLORER,
	AGENT_ROLE_REVIEWER,
	AGENT_ROLE_PLANNING,
};

/**
 * @brief The role's wire value: "main", "explorer", "reviewer" or "planning".
 *
 * @param role  Role to name.
 * @return A static string.
 */

const char *agent_role_str(enum agent_role role);

/**
 * @brief Reads a role from its wire value.
 *
 * @param value  Text to read; NULL matches nothing.
 * @param role   Receives the role when the text names one.
 * @return false when the text names no role, and then *role is untouched.
 */

bool agent_role_parse(const char *value, enum agent_role *role);

/**
 * @brief What one role is given: its prompt, its tools and its budgets.
 *
 * Immutable once built. Every role but MAIN is read-only by construction:
 * agent_role_spec_new() refuses a specification that says otherwise.
 */

struct agent_role_spec {
	enum agent_role role;
	const char *prompt_addition;
	struct sp_set *allowed_tool_names;
	const char *execution_mode;
	int64_t max_model_turns;
	int64_t max_tool_calls;
	int64_t context_limit;
	bool can_write_memory;
	bool web_access;
	bool checkpoint_access;
	bool recursive_delegation;
	const char *model_override; /**< NULL keeps the session's model. */
};

/**
 * @brief The optional fields of a role specification; all off by default.
 */

struct agent_role_spec_opts {
	bool can_write_memory;
	bool web_access;
	bool checkpoint_access;
	bool recursive_delegation;
	const char *model_override;
};

/**
 * @brief Builds a role specification and checks its invariants.
 *
 * @param role                Role being specified.
 * @param prompt_addition     Instructions added to the role's system prompt.
 * @param allowed_tool_names  Tools the role may be handed; the set is copied.
 * @param execution_mode      Execution mode; "safe" for every specialized role.
 * @param max_model_turns     Model turn budget.
 * @param max_tool_calls      Tool call budget.
 * @param context_limit       Context size, in tokens.
 * @param opts                Optional fields; NULL leaves them all off.
 * @return The specification; NULL with a pending error when it is refused.
 * @exception ValueError when a budget is below 1, or when a role other than
 *            MAIN leaves safe mode, receives write, web or checkpoint access,
 *            or may delegate recursively.
 */

struct agent_role_spec *agent_role_spec_new(enum agent_role role, const char *prompt_addition,
					    const struct sp_set *allowed_tool_names,
					    const char *execution_mode, int64_t max_model_turns,
					    int64_t max_tool_calls, int64_t context_limit,
					    const struct agent_role_spec_opts *opts);

/**
 * @brief Proves the registry exposes this role exactly what it declares.
 *
 * Checked in both directions: every tool the role names must be registered
 * and visible to it, and every tool it will be handed must be one the role
 * is allowed to have.
 *
 * @param self      Role specification.
 * @param registry  Registry the role's tools are taken from.
 * @return 0 when the registry matches; -1 with a pending error otherwise.
 * @exception ValueError when a named tool is missing or hidden, or when an
 *            exposed tool is mutating, or is a web or memory tool the role
 *            was not granted.
 */

int agent_role_spec_validate_registry(const struct agent_role_spec *self,
				      struct tool_registry *registry);

/** @brief System prompt addition of the Explorer role. */

#define AGENT_ROLES_EXPLORER_INSTRUCTIONS \
	"You are a repository Explorer. Investigate the requested codebase question using\n" \
	"only grounded local evidence. You are read-only: never modify files, durable\n" \
	"memory, checkpoints, or repository state. Return concise JSON with keys summary,\n" \
	"key_findings, relevant_files, entry_points, symbols, call_chains, tests,\n" \
	"architecture, uncertainties, unanswered_questions, and evidence_references.\n" \
	"Relevant files should be ordered most important first. Do not include hidden\n" \
	"reasoning or a transcript; cite paths and symbols instead.\n"

/**
 * @brief Budgets of the Explorer role.
 *
 * A field left at 0 (or NULL) takes its default: 8 model turns, 16 tool
 * calls, a context of 32768 tokens, and the session's model.
 */

struct agent_roles_explorer_role_opts {
	int64_t max_model_turns;
	int64_t max_tool_calls;
	int64_t context_limit;
	const char *model_override;
};

/**
 * @brief The read-only role that investigates a codebase question.
 *
 * @param opts  Budgets; NULL takes every default.
 * @return The role specification; NULL with a pending error.
 * @exception ValueError when a budget is negative.
 */

struct agent_role_spec *
agent_roles_explorer_role(const struct agent_roles_explorer_role_opts *opts);

/** @brief System prompt addition of the Reviewer role. */

#define AGENT_ROLES_REVIEWER_INSTRUCTIONS \
	"You are an independent code Reviewer. Evaluate the supplied requirements,\n" \
	"grounded diff, project rules, and verification evidence from a fresh context.\n" \
	"You are strictly read-only. Reject only grounded requirement, correctness,\n" \
	"compatibility, security, scope, or verification problems—not subjective style.\n" \
	"Return concise JSON with verdict (accept, repair_required, or blocked), confidence,\n" \
	"findings, requirement_coverage, verification_assessment, suspected_regressions,\n" \
	"unrelated_changes, test_gaps, security_concerns, recommended_repairs, and\n" \
	"evidence_references. Each finding has severity, category, description,\n" \
	"affected_path, requirement_reference, evidence_reference, confidence, blocking,\n" \
	"and suggested_remediation. Never include hidden reasoning or a transcript.\n"

/**
 * @brief Budgets of the Reviewer role.
 *
 * A field left at 0 (or NULL) takes its default: 8 model turns, 16 tool
 * calls, a context of 32768 tokens, and the session's model.
 */

struct agent_roles_reviewer_role_opts {
	int64_t max_model_turns;
	int64_t max_tool_calls;
	int64_t context_limit;
	const char *model_override;
};

/**
 * @brief The read-only role that reviews a change from a fresh context.
 *
 * @param opts  Budgets; NULL takes every default.
 * @return The role specification; NULL with a pending error.
 * @exception ValueError when a budget is negative.
 */

struct agent_role_spec *
agent_roles_reviewer_role(const struct agent_roles_reviewer_role_opts *opts);

/** @brief System prompt addition of the Planning role. */

#define AGENT_ROLES_PLANNING_INSTRUCTIONS \
	"Create a small ordered plan from grounded requirements and repository evidence.\n" \
	"You are read-only and must not claim implementation, verification, or review has\n" \
	"completed. Return structured plan steps without hidden reasoning.\n"

/**
 * @brief Budgets of the Planning role.
 *
 * A field left at 0 takes its default: 2 model turns, 6 tool calls and a
 * context of 16384 tokens.
 */

struct agent_roles_planning_role_opts {
	int64_t max_model_turns;
	int64_t max_tool_calls;
	int64_t context_limit;
};

/**
 * @brief The read-only role that turns grounded requirements into a plan.
 *
 * @param opts  Budgets; NULL takes every default.
 * @return The role specification; NULL with a pending error.
 * @exception ValueError when a budget is negative.
 */

struct agent_role_spec *
agent_roles_planning_role(const struct agent_roles_planning_role_opts *opts);

#endif
