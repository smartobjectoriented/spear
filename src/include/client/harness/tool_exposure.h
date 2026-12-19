/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Deterministic role-aware tool exposure without semantic tool search.
 *
 * Decides which registered tools a role is shown for an objective. Narrowing
 * the set is not only a policy matter: every schema is spent from the model's
 * context window.
 */

#ifndef HARNESS_TOOL_EXPOSURE_H
#define HARNESS_TOOL_EXPOSURE_H

#include <common/sp.h>

#include <client/agent/integration/agent_roles.h>

class ToolDefinition;
class ToolExposurePolicy;
class ToolRegistry;
class ToolView;

/** @brief Identifier of the rule a read-only turn is given. */

#define TOOL_EXPOSURE_READ_ONLY_RULE_ID "task:read_only"

/**
 * @brief What a turn is told when the request prohibited changes.
 *
 * It lives beside the decision that produces it (tool_view.read_only), so the
 * rule the model reads and the boundary the harness enforces are the same
 * judgement.
 */

#define TOOL_EXPOSURE_READ_ONLY_RULE \
	"READ-ONLY TASK: The user explicitly prohibited changes. Do not edit, " \
	"repair or compile. Run tests only if the user asked for them: they run " \
	"with the trees read-only. Gather only the evidence needed to answer " \
	"the stated question, then answer immediately."

/**
 * @brief What a turn is told when the request is a question about a change.
 *
 * The same boundary, reached by a question rather than a prohibition: the
 * turn owes the feasibility, the files and the trade-offs, and leaves the
 * change to be asked for.
 */

#define TOOL_EXPOSURE_ADVISORY_RULE \
	"READ-ONLY TASK: The user asked whether or how something could be " \
	"changed; they did not ask for the change. Investigate as much as the " \
	"answer needs, then answer it: whether it is feasible, what would have " \
	"to change and in which files, and the trade-offs. Do not edit files or " \
	"run commands that modify the tree -- the change is theirs to request."

/**
 * @brief The tools one role is shown for one objective.
 *
 * Immutable once built.
 */

class ToolView {
public:
	enum agent_role role;
	Strv *names;         /**< Names of the definitions, in the same order. */
	Vec *definitions;    /**< ToolDefinition *. */
	int64_t schema_token_estimate; /**< What the schemas cost in the context window. */
	bool approximate;              /**< true by default: the estimate is not a count. */
	const char *reason;            /**< "static role view" by default. */

	/**
	 * The request forbade changing anything. An instruction it gave, not a
	 * guess about what the task needs, so it binds the command boundary too.
	 */

	bool read_only;

	/**
	 * Read-only because the request is a question about a change, not a
	 * prohibition. The boundary is the same; what the turn is told is not.
	 */

	bool advisory;

	/**
	 * @brief Builds a view with its required fields.
	 *
	 * The other fields start as: approximate, the reason "static role view",
	 * neither read-only nor advisory. Set them directly.
	 *
	 * @param role                   Role the view is for.
	 * @param names                  Tool names, kept by reference.
	 * @param definitions            Vector of ToolDefinition *, kept by reference.
	 * @param schema_token_estimate  Estimated size of the schemas, in tokens.
	 * @return The view.
	 */

	static ToolView *create(enum agent_role role, Strv *names,
					Vec *definitions, int64_t schema_token_estimate);
};

/**
 * @brief The policy that selects a role's tools; it holds no state of its own.
 */

/**
 * @brief The exposure policy; it holds no state.
 */

class ToolExposurePolicy {
public:
	int unused; /**< Keeps the struct non-empty. */

	/**
	 * @brief Builds an exposure policy.
	 *
	 * @return The policy.
	 */

	static ToolExposurePolicy *create();

	/**
	 * @brief Tells whether the request forbids changing anything, or only asks.
	 *
	 * A question about a change ("could we move X to Y?") is answered by reading,
	 * so it gets the same boundary as a prohibition: no write tools, and commands
	 * without workspace write.
	 *
	 * @param objective  The request; NULL reads as "".
	 * @return true when the turn is read-only. false is also returned with a
	 *         pending error when the request could not be classified.
	 */

	static bool read_only_intent(const char *objective);

	/**
	 * @brief Says what in the request made the turn read-only.
	 *
	 * Quoted back in a refusal, so that the model and the operator see that the
	 * turn's own words withheld the write, not the session's mode.
	 *
	 * @param objective  The request; NULL reads as "".
	 * @return `the request says "<the words>"` for an explicit prohibition, a
	 *         fixed sentence for a question about a change, "" when nothing made
	 *         the turn read-only; NULL with a pending error when the request
	 *         could not be classified.
	 */

	static const char *read_only_reason(const char *objective);

	/**
	 * @brief Tells whether the request is a question about a change that asks
	 *        for none and prohibits none.
	 *
	 * @param objective  The request; NULL reads as "".
	 * @return true for such a question. false is also returned with a pending
	 *         error when the request could not be classified.
	 */

	static bool advisory_intent(const char *objective);

	/**
	 * @brief Gives the tools a role keeps no matter what the objective says.
	 *
	 * The floor guarantees a way to work; it does not grant one the request
	 * refused. The main role keeps reading, searching, editing and running; a
	 * read-only turn and every other role keep the reading tools only.
	 *
	 * @param role       Role asked about.
	 * @param read_only  The request forbade changes.
	 * @param toolset    "coding" for the coding vocabulary; NULL or anything else
	 *                   for the native one.
	 * @return A new list of tool names.
	 */

	static Strv *floor(enum agent_role role, bool read_only, const char *toolset);

	/**
	 * @brief Selects the tools a role may see for an objective.
	 *
	 * An explicit prohibition wins over every verb the objective holds. The
	 * specialised roles never see a mutating, web or memory tool; the main role
	 * sees mutating tools only when the task changes something. The floor then
	 * goes back in from the tools the role was already allowed, and a turn that
	 * asked about the bound document alone loses the tools that reach a working
	 * tree. The coding view shows the coding schemas in place of the registered
	 * ones.
	 *
	 * @param registry   Registry the tools are taken from.
	 * @param role       Role the view is for; ignored when @p role_spec is given.
	 * @param role_spec  A role specification, whose role and allowed tool names
	 *                   are then used; NULL to select for @p role alone.
	 * @param opts       What is known about the turn; NULL for the defaults.
	 * @return The view; NULL with a pending error.
	 * @exception OSError when the coding view needs the schema file and cannot read it.
	 * @exception JSONDecodeError when that file is not valid JSON.
	 */

	ToolView *select(ToolRegistry *registry, enum agent_role role,
				 const AgentRoleSpec *role_spec,
				 const struct tool_exposure_policy_select_opts *opts);
};

/**
 * @brief What ToolExposurePolicy::select() knows about the turn.
 *
 * A zeroed structure is the defaults: an empty objective, mutation read from
 * the objective, no web, no memory write, no bound standard, no prior scope,
 * the native toolset, retrieval available, no GitLab merge or API.
 */

struct tool_exposure_policy_select_opts {
	const char *objective; /**< The request; NULL reads as "". */

	/**
	 * A bool when the caller already knows whether the task changes
	 * something; NULL to read it from the objective's verbs.
	 */

	const sp_val *mutation_expected;
	bool web_enabled;          /**< The session allows the web tools. */
	bool memory_write_enabled; /**< The session allows durable memory writes. */
	bool standard_bound;       /**< A normative corpus is bound to the session. */

	/** What the turn before this one was about; NULL when unknown. */

	const char *prior_scope;
	const char *toolset;         /**< "coding" for the coding view; NULL otherwise. */
	bool retrieval_unavailable;  /**< No index is attached: search_corpus is withheld. */
	bool gitlab_merge_enabled;   /**< The operator configured a GitLab project. */
	bool gitlab_api_enabled;     /**< The operator configured a GitLab token. */
	bool github_merge_enabled;   /**< The operator configured a GitHub repository. */
	bool browser_enabled;        /**< The session may reach the controller's browser. */
	bool editor_enabled;         /**< The operator's program is an editor. */
};

/**
 * @brief Whether a tool is one of the general GitLab tools, exposed by configuration.
 *
 * @param name  The tool name.
 * @return true for gitlab_api, gitlab_graphql and the three GitLab reports.
 */

bool tool_exposure_gitlab_api_tool(const char *name);

#endif
