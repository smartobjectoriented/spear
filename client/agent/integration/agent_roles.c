/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Small provider-neutral role policies for specialized agent contexts.
 */

#include "agent/integration/agent_roles.h"

#include "harness/tool_registry.h"

const char *agent_role_str(enum agent_role role)
{
	switch (role) {
	case AGENT_ROLE_MAIN:
		return "main";
	case AGENT_ROLE_EXPLORER:
		return "explorer";
	case AGENT_ROLE_REVIEWER:
		return "reviewer";
	case AGENT_ROLE_PLANNING:
		return "planning";
	}

	return "main";
}

bool agent_role_parse(const char *value, enum agent_role *role)
{
	static const enum agent_role roles[] = {
		AGENT_ROLE_MAIN, AGENT_ROLE_EXPLORER, AGENT_ROLE_REVIEWER, AGENT_ROLE_PLANNING,
	};
	size_t i;

	if (!value)
		return false;

	for (i = 0; i < SP_ARRAY_LEN(roles); i++) {
		if (sp_streq(value, agent_role_str(roles[i]))) {
			*role = roles[i];

			return true;
		}
	}

	return false;
}

struct agent_role_spec *agent_role_spec_new(enum agent_role role, const char *prompt_addition,
					    const struct sp_set *allowed_tool_names,
					    const char *execution_mode, int64_t max_model_turns,
					    int64_t max_tool_calls, int64_t context_limit,
					    const struct agent_role_spec_opts *opts)
{
	struct agent_role_spec *self = SP_NEW(struct agent_role_spec);

	self->role = role;
	self->prompt_addition = prompt_addition;
	self->allowed_tool_names = allowed_tool_names ? sp_set_copy(allowed_tool_names)
						      : sp_set_new();
	self->execution_mode = execution_mode;
	self->max_model_turns = max_model_turns;
	self->max_tool_calls = max_tool_calls;
	self->context_limit = context_limit;

	if (opts) {
		self->can_write_memory = opts->can_write_memory;
		self->web_access = opts->web_access;
		self->checkpoint_access = opts->checkpoint_access;
		self->recursive_delegation = opts->recursive_delegation;
		self->model_override = opts->model_override;
	}

	if (max_model_turns < 1 || max_tool_calls < 1 || context_limit < 1)
		return sp_raise(&ValueError, "role budgets must be positive");

	/*
	 * Every specialized role is read-only by construction. MAIN is the sole
	 * exception, so these invariants are asserted here rather than trusted
	 * to whoever builds the spec.
	 */

	if (role == AGENT_ROLE_EXPLORER || role == AGENT_ROLE_REVIEWER ||
	    role == AGENT_ROLE_PLANNING) {
		if (!sp_streq(execution_mode, "safe"))
			return sp_raise(&ValueError, "%s must use safe execution mode",
					agent_role_str(role));

		if (self->can_write_memory || self->web_access || self->checkpoint_access)
			return sp_raise(&ValueError,
					"%s cannot receive write, web, or checkpoint access",
					agent_role_str(role));

		if (self->recursive_delegation)
			return sp_raise(&ValueError, "%s cannot recursively delegate",
					agent_role_str(role));
	}

	return self;
}

int agent_role_spec_validate_registry(const struct agent_role_spec *self,
				      struct tool_registry *registry)
{
	struct tool_registry_list_specs_opts filters = {
		.role = agent_role_str(self->role),
		.names = self->allowed_tool_names,
	};
	struct sp_set *exposed = sp_set_new();
	struct sp_vec *specs;
	size_t i;

	specs = tool_registry_list_specs(registry, &filters);

	if (!specs)
		return -1;

	for (i = 0; i < specs->len; i++)
		sp_set_add(exposed, SP_VEC_AT(struct tool_spec, specs, i)->name);

	if (!sp_set_eq(exposed, self->allowed_tool_names)) {
		const char *missing = sp_join(", ", sp_set_sorted(sp_set_difference(
								  self->allowed_tool_names,
								  exposed)));

		return SP_RAISE_INT(&ValueError, "role tools are not registered/visible: %s",
				    missing);
	}

	for (i = 0; i < specs->len; i++) {
		const struct tool_spec *spec = SP_VEC_AT(struct tool_spec, specs, i);

		if (spec->mutability == TOOL_MUTABILITY_MUTATING)
			return SP_RAISE_INT(&ValueError, "role exposes mutating tool: %s",
					    spec->name);

		if (spec->category == TOOL_CATEGORY_WEB && !self->web_access)
			return SP_RAISE_INT(&ValueError, "role exposes web tool: %s", spec->name);

		if (spec->category == TOOL_CATEGORY_MEMORY && !self->can_write_memory)
			return SP_RAISE_INT(&ValueError, "role exposes memory-write tool: %s",
					    spec->name);
	}

	return 0;
}

/**
 * @brief Builds one of the three read-only roles over bash and search_corpus.
 *
 * @param role             Role being built.
 * @param instructions     Its system prompt addition.
 * @param max_model_turns  Model turn budget.
 * @param max_tool_calls   Tool call budget.
 * @param context_limit    Context size, in tokens.
 * @param model_override   Model to use, or NULL for the session's.
 * @return The role specification; NULL with a pending error.
 */

static struct agent_role_spec *read_only_role(enum agent_role role, const char *instructions,
					      int64_t max_model_turns, int64_t max_tool_calls,
					      int64_t context_limit, const char *model_override)
{
	struct agent_role_spec_opts opts = { .model_override = model_override };

	return agent_role_spec_new(role, instructions, sp_set_of("bash", "search_corpus", NULL),
				   "safe", max_model_turns, max_tool_calls, context_limit, &opts);
}

struct agent_role_spec *
agent_roles_explorer_role(const struct agent_roles_explorer_role_opts *opts)
{
	return read_only_role(AGENT_ROLE_EXPLORER, AGENT_ROLES_EXPLORER_INSTRUCTIONS,
			      opts && opts->max_model_turns ? opts->max_model_turns : 8,
			      opts && opts->max_tool_calls ? opts->max_tool_calls : 16,
			      opts && opts->context_limit ? opts->context_limit : 32768,
			      opts ? opts->model_override : NULL);
}

struct agent_role_spec *
agent_roles_reviewer_role(const struct agent_roles_reviewer_role_opts *opts)
{
	return read_only_role(AGENT_ROLE_REVIEWER, AGENT_ROLES_REVIEWER_INSTRUCTIONS,
			      opts && opts->max_model_turns ? opts->max_model_turns : 8,
			      opts && opts->max_tool_calls ? opts->max_tool_calls : 16,
			      opts && opts->context_limit ? opts->context_limit : 32768,
			      opts ? opts->model_override : NULL);
}

struct agent_role_spec *
agent_roles_planning_role(const struct agent_roles_planning_role_opts *opts)
{
	return read_only_role(AGENT_ROLE_PLANNING, AGENT_ROLES_PLANNING_INSTRUCTIONS,
			      opts && opts->max_model_turns ? opts->max_model_turns : 2,
			      opts && opts->max_tool_calls ? opts->max_tool_calls : 6,
			      opts && opts->context_limit ? opts->context_limit : 16384, NULL);
}
