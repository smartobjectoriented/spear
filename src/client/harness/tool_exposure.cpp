/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Deterministic role-aware tool exposure without semantic tool search.
 *
 * The tools a role is shown follow its role, the toolset and what the
 * request says: an explicit prohibition or a question about a change makes
 * the turn read-only, and a floor of tools always goes back in.
 */

#include <client/harness/tool_exposure.h>

#include <common/sp.h>
#include <common/sp_re.h>

#include <client/agent/integration/agent_notes.h>
#include <client/harness/tool_registry.h>
#include <client/models/model_backend.h>
#include <client/task/classification/answer_scope.h>
#include <client/task/classification/request_intent.h>

/*
 * The inflections matter as much as the stems: `\bchange\b` does not match
 * "do the necessary changes", which is a writing request by any reading.
 */

#define MUTATION                                                                         \
	"\\b(add|append|change|correct|create|delete|edit|fix|implement|improve|"        \
	"migrate|modify|patch|refactor|remove|rename|repair|replace|rework|"             \
	"update|write)(?:s|es|d|ed|ing)?\\b"

/*
 * Memory needs a sign the task calls for it: remember mutates durable
 * state, so exposing it unasked invites writes nobody wanted.
 */

#define MEMORY "\\bremember|durable memory|save .*memory\\b"

/*
 * fetch_url retrieves one named address, so an objective that names no
 * address and no network has nothing for it to do.
 */

#define NETWORK_INTENT                                                                   \
	"https?://|www\\.|\\b(url|urls|link|links|website|web|webpage|online|"           \
	"internet|download|downloaded|fetch|fetching|curl|wget|http|https|"              \
	"browse|page|pdf|datasheet|upstream|changelog|release notes)\\b"

/*
 * An explicit prohibition, and only an explicit one: its object has to be
 * general, because a prohibition scoped to one named file is a writing task
 * that names something to leave alone. "read-only" is the task's own mode
 * only when nothing names a thing it describes.
 */

#define GENERIC_OBJECT                                                                   \
	"(?:\\s+(?:any\\s+)?(?:files?|anything|the\\s+"                                  \
	"(?:code|files?|repository|repo|tree|workspace|project)))?"

#define TASK_NOUN                                                                        \
	"(?:pass|task|review|investigation|analysis|audit|mode|session|"                 \
	"turn|run|inspection|access|question|request|look|check|"                        \
	"exploration|survey|diagnosis|assessment|answer)"

#define READ_ONLY_INTENT                                                                 \
	"\\b(?:be|stay|remain|keep\\s+(?:it|this|everything)|work|act|operate|"          \
	"proceed|strictly|purely|only)\\s+read[-\\s]only\\b"                             \
	"|\\bread[-\\s]only\\b(?=\\s*(?:[.,;:!)]|$)|\\s+(?:and|then|please)\\b|\\s+"     \
	TASK_NOUN "\\b)"                                                                 \
	"|\\bwithout\\s+(?:editing|modifying|changing|writing|touching)"                 \
	GENERIC_OBJECT "\\s*(?:[.,;!]|$)"                                                \
	"|\\b(?:do\\s+not|don'?t|never)\\s+"                                             \
	"(?:edit|modify|change|write(?:\\s+to)?|touch)"                                  \
	GENERIC_OBJECT "\\s*(?:[.,;!]|$)"

/* The tools a local project turn always has, whatever the objective says. */

static const char *const read_floor[] = { "bash", "search_corpus" };
static const char *const write_floor[] = { "edit_file", "write_file" };

/*
 * The coding toolset: every tool an implementation turn sees is one the
 * agent core executes. delete_file is SPEARKA's, so that every deletion is a
 * declared, audited file operation.
 */

static const char *const coding_read[] = { "read_file", "search_files", "terminal" };
static const char *const coding_write[] = { "patch", "write_file", "delete_file" };

/*
 * The editor's tool reaches the operator's VS Code, through its panel.
 *
 * The browser tools reach a controller-held browser, not the workspace or the
 * network's endpoints, so they belong to a coding turn too. Which of the two
 * a mutating call needs is decided by the handler at the call, never by a
 * keyword in the request.
 */

static const char *const coding_browser[] = { "browser_list", "browser_call", "editor" };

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

ToolView *ToolView::create(enum agent_role role, Strv *names,
				   Vec *definitions, int64_t schema_token_estimate)
{
	ToolView *self = SP_NEW(ToolView);

	self->role = role;
	self->names = names;
	self->definitions = definitions;
	self->schema_token_estimate = schema_token_estimate;
	self->approximate = true;
	self->reason = "static role view";
	self->read_only = false;
	self->advisory = false;

	return self;
}

/**
 * @brief Builds an exposure policy.
 *
 * @return The policy.
 */

ToolExposurePolicy *ToolExposurePolicy::create()
{
	return SP_NEW(ToolExposurePolicy);
}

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

bool ToolExposurePolicy::read_only_intent(const char *objective)
{
	const char *reason = ToolExposurePolicy::read_only_reason(objective);

	return !sp_empty(reason);
}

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

const char *ToolExposurePolicy::read_only_reason(const char *objective)
{
	const Match *found = Re::search_p(READ_ONLY_INTENT, SP_RE_I,
						      sp_or(objective, ""));
	bool advisory;

	if (found)
		return sp_fmt("the request says \"%s\"", sp_strip(Match::group(found, 0)));

	if (sp_err())
		return NULL;

	advisory = ToolExposurePolicy::advisory_intent(objective);

	if (sp_err())
		return NULL;

	if (advisory)
		return "the request asks whether or how to change something, not for the change";

	return "";
}

/**
 * @brief Tells whether the request is a question about a change that asks
 *        for none and prohibits none.
 *
 * @param objective  The request; NULL reads as "".
 * @return true for such a question. false is also returned with a pending
 *         error when the request could not be classified.
 */

bool ToolExposurePolicy::advisory_intent(const char *objective)
{
	if (Re::search_p(READ_ONLY_INTENT, SP_RE_I, sp_or(objective, "")))
		return false;

	if (sp_err())
		return false;

	return request_intent_advisory(sp_or(objective, ""), agent_notes_write_request_re());
}

/**
 * @brief Appends the names of a table to a list.
 *
 * @param out    List appended to.
 * @param names  Table of names.
 * @param count  Number of names.
 */

static void push_all(Strv *out, const char *const *names, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++)
		out->push(names[i]);
}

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

Strv *ToolExposurePolicy::floor(enum agent_role role, bool read_only, const char *toolset)
{
	Strv *out = Strv::create();

	if (sp_streq(toolset, "coding")) {
		push_all(out, coding_read, SP_ARRAY_LEN(coding_read));

		if (role == AGENT_ROLE_MAIN && !read_only)
			push_all(out, coding_write, SP_ARRAY_LEN(coding_write));

		return out;
	}

	push_all(out, read_floor, SP_ARRAY_LEN(read_floor));

	if (role == AGENT_ROLE_MAIN && !read_only)
		push_all(out, write_floor, SP_ARRAY_LEN(write_floor));

	return out;
}

/**
 * @brief Tells whether a name is in a table.
 *
 * @param names  Table of names.
 * @param count  Number of names.
 * @param name   Name to find.
 * @return true when the table holds it.
 */

static bool in_table(const char *const *names, size_t count, const char *name)
{
	size_t i;

	for (i = 0; i < count; i++) {
		if (sp_streq(names[i], name))
			return true;
	}

	return false;
}

/**
 * @brief Whether a tool is one of the general GitLab tools, exposed by configuration.
 *
 * @param name  The tool name.
 * @return true for gitlab_api, gitlab_graphql and the three GitLab reports.
 */

bool tool_exposure_gitlab_api_tool(const char *name)
{
	static const char *const names[] = { "gitlab_api", "gitlab_graphql",
					     "gitlab_pipeline_status", "gitlab_job_log",
					     "gitlab_pages_status" };

	return in_table(names, SP_ARRAY_LEN(names), name);
}

/**
 * @brief Decides whether one candidate passes the objective's filters.
 *
 * @param tool       Candidate spec.
 * @param role       Role the view is for.
 * @param opts       What is known about the turn.
 * @param objective  The request.
 * @param read_only  The turn is read-only.
 * @param mutation   The task changes something.
 * @return true to select it.
 */

static bool selects(const ToolSpec *tool, enum agent_role role,
		    const struct tool_exposure_policy_select_opts *opts, const char *objective,
		    bool read_only, bool mutation)
{
	/* The standard tools answer against a bound normative corpus. */

	if (sp_startswith(tool->name, "standard.") && !opts->standard_bound)
		return false;

	/* Specialised roles are read-only. */

	if (role == AGENT_ROLE_EXPLORER || role == AGENT_ROLE_REVIEWER ||
	    role == AGENT_ROLE_PLANNING) {
		if (tool->mutability == TOOL_MUTABILITY_MUTATING)
			return false;

		if (tool->category == TOOL_CATEGORY_WEB || tool->category == TOOL_CATEGORY_MEMORY)
			return false;
	} else if (tool->mutability == TOOL_MUTABILITY_MUTATING &&
		   (read_only || (tool->category != TOOL_CATEGORY_MEMORY &&
				  !sp_streq(tool->name, "gitlab_mr_merge") && !mutation))) {
		return false;
	}

	/*
	 * The plan opens the write gate, which only exists where there is both
	 * an authoritative source to satisfy and a request to change the code.
	 */

	if (sp_streq(tool->name, "plan_change") && !(opts->standard_bound && mutation))
		return false;

	/* The editor is local: it does not go with the network. */

	if (sp_streq(tool->name, "editor"))
		return opts->editor_enabled;

	if (tool->category == TOOL_CATEGORY_WEB && !opts->web_enabled)
		return false;

	/* The merge tool is exposed by configuration, never by wording. */

	if (sp_streq(tool->name, "gitlab_mr_merge") && !opts->gitlab_merge_enabled)
		return false;

	if (sp_streq(tool->name, "github_mr_merge") && !opts->github_merge_enabled)
		return false;

	if (tool_exposure_gitlab_api_tool(tool->name) && !opts->gitlab_api_enabled)
		return false;

	/* The browser tools are exposed by the session's configuration, never by wording. */

	if ((sp_streq(tool->name, "browser_list") || sp_streq(tool->name, "browser_call")) &&
	    !opts->browser_enabled)
		return false;

	if (sp_streq(tool->name, "search_corpus") && opts->retrieval_unavailable)
		return false;

	if (sp_streq(tool->name, "fetch_url") && !sp_streq(opts->toolset, "coding") &&
	    !Re::search_p(NETWORK_INTENT, SP_RE_I, objective))
		return false;

	if (tool->category == TOOL_CATEGORY_MEMORY &&
	    !(opts->memory_write_enabled && Re::search_p(MEMORY, SP_RE_I, objective)))
		return false;

	return true;
}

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

ToolView *ToolExposurePolicy::select(ToolRegistry *registry, enum agent_role role,
					     const AgentRoleSpec *role_spec,
					     const struct tool_exposure_policy_select_opts *opts)
{
	static const struct tool_exposure_policy_select_opts defaults = {};
	struct tool_registry_list_specs_opts filters = { 0 };
	enum agent_role role_name = role_spec ? role_spec->role : role;
	bool coding;
	Vec *listed;
	Vec *candidates = Vec::create();
	Vec *selected = Vec::create();
	Vec *definitions = Vec::create();
	Strv *names = Strv::create();
	Strv *floor;
	Set *keep;
	const char *objective;
	sp_val *overrides;
	bool read_only;
	bool withhold_local;
	bool mutation;
	bool advisory;
	int64_t chars = 0;
	ToolView *view;
	size_t i;

	if (!opts)
		opts = &defaults;

	objective = sp_or(opts->objective, "");
	coding = sp_streq(opts->toolset, "coding");
	filters.role = agent_role_str(role_name);
	filters.model_visible = spv_bool(true);
	filters.names = role_spec ? role_spec->allowed_tool_names : NULL;
	filters.toolset = coding ? "coding" : "default";
	listed = registry->list_specs(&filters);

	/*
	 * The task type picks the vocabulary: a coding turn gets the coding
	 * tools and the public web reads, other views keep their own.
	 */

	for (i = 0; i < listed->len; i++) {
		const ToolSpec *tool = static_cast<const ToolSpec*>(listed->items[i]);
		bool keep_it;

		if (coding)
			keep_it = in_table(coding_read, SP_ARRAY_LEN(coding_read), tool->name) ||
				  in_table(coding_write, SP_ARRAY_LEN(coding_write), tool->name) ||
				  in_table(coding_browser, SP_ARRAY_LEN(coding_browser),
					   tool->name) ||
				  sp_streq(tool->name, "search_internet") ||
				  sp_streq(tool->name, "fetch_url");
		else
			keep_it = !(ToolRegistry::coding_tool_names())->contains(tool->name);

		if (keep_it)
			candidates->push((void *)tool);
	}

	/* An explicit prohibition first: it wins over every verb found. */

	read_only = ToolExposurePolicy::read_only_intent(objective);

	if (sp_err())
		return NULL;

	withhold_local = answer_scope_withholds_local_tools(
		answer_scope_of(objective, opts->prior_scope, opts->standard_bound, false),
		opts->standard_bound);

	if (sp_err())
		return NULL;

	if (read_only)
		mutation = false;
	else if (opts->mutation_expected)
		mutation = spv_truthy(opts->mutation_expected);
	else
		mutation = Re::search_p(MUTATION, SP_RE_I, objective) != NULL;

	for (i = 0; i < candidates->len; i++) {
		const ToolSpec *tool = static_cast<const ToolSpec*>(candidates->items[i]);

		if (selects(tool, role_name, opts, objective, read_only, mutation))
			selected->push((void *)tool);
	}

	/*
	 * The floor goes back in, in registry order, and only from tools this
	 * role was already allowed.
	 */

	floor = ToolExposurePolicy::floor(role_name, read_only, opts->toolset);
	keep = Set::create();

	for (i = 0; i < selected->len; i++)
		Set::add(keep, ((const ToolSpec *)selected->items[i])->name);

	for (i = 0; i < candidates->len; i++) {
		const ToolSpec *tool = static_cast<const ToolSpec*>(candidates->items[i]);

		if (floor->contains(tool->name))
			Set::add(keep, tool->name);
	}

	selected = Vec::create();

	for (i = 0; i < candidates->len; i++) {
		const ToolSpec *tool = static_cast<const ToolSpec*>(candidates->items[i]);

		if (Set::has(keep, tool->name))
			selected->push((void *)tool);
	}

	/*
	 * A turn that asked about the bound document, and named nothing local,
	 * is not offered the tools that reach a working tree, the floor
	 * included.
	 */

	if (withhold_local) {
		Vec *kept = Vec::create();

		for (i = 0; i < selected->len; i++) {
			const ToolSpec *tool = static_cast<const ToolSpec*>(selected->items[i]);

			if (!Set::has(answer_scope_local_categories(),
					tool_category_str(tool->category)))
				kept->push((void *)tool);
		}

		selected = kept;
	}

	/* The coding view shows the model schemas in place of the registered ones. */

	if (coding) {
		overrides = ToolRegistry::coding_schemas();

		if (!overrides)
			return NULL;
	} else {
		overrides = spv_dict();
	}

	for (i = 0; i < selected->len; i++) {
		const ToolSpec *tool = static_cast<const ToolSpec*>(selected->items[i]);
		const sp_val *override = spv_get(overrides, tool->name);
		ToolDefinition *item;

		if (spv_has(overrides, tool->name))
			item = ToolDefinition::create(tool->name,
						   spv_to_str(spv_get(override, "description")),
						   spv_copy(spv_get(override, "parameters")));
		else
			item = ToolDefinition::create(tool->name, tool->description,
						   spv_copy(tool->input_schema));

		definitions->push(item);
		names->push(item->name);
		chars += (int64_t)(sp_cplen(item->name) + sp_cplen(item->description) +
				   sp_cplen(sp_json_dumps_ex(item->input_schema, SP_JSON_SORT_KEYS,
							     -1)));
	}

	advisory = read_only && ToolExposurePolicy::advisory_intent(objective);

	if (sp_err())
		return NULL;

	view = ToolView::create(role_name, names, definitions, chars / 4 + (chars ? 1 : 0));
	view->approximate = true;

	if (advisory)
		view->reason = "advisory question";
	else if (read_only)
		view->reason = "explicit read-only request";
	else
		view->reason = "deterministic role/task category exposure";

	view->read_only = read_only;
	view->advisory = advisory;

	return view;
}
