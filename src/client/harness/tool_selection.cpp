/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Which family of tools a turn is offered: the family follows the phase, the
 * members follow the exposure policy, and every visible tool must be
 * executable with every argument it declares.
 */

#include <client/harness/tool_selection.h>

#include <common/sp.h>

#include <client/agent/dispatch.h>
#include <client/context/context_selection.h>
#include <client/harness/tool_registry.h>
#include <client/models/model_backend.h>

SP_EXC_DEFINE(tool_selection_ToolContractError, RuntimeError);

/**
 * @brief The deterministic selector; it holds no state.
 */

struct deterministic_tool_selector {
	int unused; /**< Keeps the struct non-empty. */
};

/**
 * @brief Gives the phases an external family may join.
 *
 * Those that run on the coding core: IMPLEMENTATION, GENERAL and
 * MIXED_IMPLEMENTATION. Nothing normative, and never the orchestrator's check.
 *
 * @return The shared set of phase names: do not modify it.
 */

const struct sp_set *tool_selection_external_phases(void)
{
	static const struct sp_set *phases;

	if (!phases)
		phases = sp_set_of(CONTEXT_SELECTION_IMPLEMENTATION, CONTEXT_SELECTION_GENERAL,
				   CONTEXT_SELECTION_MIXED_IMPLEMENTATION, NULL);

	return phases;
}

/**
 * @brief Gives the coding core's surface.
 *
 * "read_file", "search_files", "patch", "write_file", "delete_file" and
 * "terminal".
 *
 * @return The shared list: do not modify it.
 */

const struct sp_strv *tool_selection_coding_tools(void)
{
	static const struct sp_strv *tools;

	if (!tools)
		tools = sp_strv_of("read_file", "search_files", "patch", "write_file",
				   "delete_file", "terminal", NULL);

	return tools;
}

/**
 * @brief Gives the coding core's surface with the two web tools.
 *
 * tool_selection_coding_tools() followed by "search_internet" and
 * "fetch_url", which a session exposes only when it allows network.
 *
 * @return The shared list: do not modify it.
 */

const struct sp_strv *tool_selection_web_coding_tools(void)
{
	static const struct sp_strv *tools;

	if (!tools) {
		struct sp_strv *built = sp_strv_copy(tool_selection_coding_tools());

		sp_strv_push(built, "search_internet");
		sp_strv_push(built, "fetch_url");
		tools = built;
	}

	return tools;
}

/**
 * @brief Builds a selection with its required fields.
 *
 * families and external start empty. Set them directly.
 *
 * @param phase   Selection phase.
 * @param family  Family the phase is served by.
 * @param tools   Names of the tools offered; copied, NULL for none.
 * @param reason  Why this family.
 * @return The selection.
 */

struct tool_selection *tool_selection_new(const char *phase, const char *family,
					  const struct sp_strv *tools, const char *reason)
{
	struct tool_selection *self = SP_NEW(struct tool_selection);

	self->phase = phase;
	self->family = family;
	self->tools = tools ? sp_strv_copy(tools) : sp_strv_new();
	self->reason = reason;
	self->families = sp_strv_new();
	self->external = sp_strv_new();

	return self;
}

/**
 * @brief Gives the selection as the dict the trace records.
 *
 * @param self  Selection.
 * @return {"phase", "family", "tools", "reason", "families",
 *         "external_providers"}; "families" is the turn's own family alone
 *         when none was recorded.
 */

sp_val *tool_selection_to_val(const struct tool_selection *self)
{
	sp_val *families = self->families->len ? spv_from_strv(self->families)
					       : spv_list_of(1, spv_str(self->family));

	return spv_dict_of("phase", spv_str(self->phase), "family", spv_str(self->family),
			   "tools", spv_from_strv(self->tools), "reason", spv_str(self->reason),
			   "families", families, "external_providers",
			   spv_from_strv(self->external), NULL);
}

/**
 * @brief Builds a deterministic selector.
 *
 * @return The selector.
 */

struct deterministic_tool_selector *deterministic_tool_selector_new(void)
{
	return SP_NEW(struct deterministic_tool_selector);
}

/**
 * @brief Names the turn's own family, before any external one joins it.
 *
 * @param phase   Selection phase.
 * @param names   Names of the tools in the view.
 * @param coding  The turn runs on the coding core.
 * @return The selection; NULL with a pending error.
 * @exception tool_selection_ToolContractError when a coding view holds a tool
 *            outside the coding family.
 */

static struct tool_selection *own(const char *phase, const struct sp_strv *names, bool coding)
{
	const char *family;
	const char *why;

	if (sp_streq(phase, CONTEXT_SELECTION_MIXED_POSTCHECK))
		return tool_selection_new(phase, TOOL_SELECTION_EVIDENCE_PROVIDERS, NULL,
					  "tool-less adjudication; the evidence providers belong "
					  "to the orchestrator");

	if (coding) {
		/*
		 * The web pair belongs to the coding core when the session
		 * exposes it. A name outside both is a contract failure.
		 */

		struct sp_set *stray = sp_set_difference(
			sp_set_from_strv(names), sp_set_from_strv(tool_selection_web_coding_tools()));

		if (sp_set_len(stray))
			return static_cast<struct tool_selection*>(sp_raise(&tool_selection_ToolContractError,
					"%s: tools outside the coding family: %s", phase,
					sp_join(", ", sp_set_sorted(stray))));

		if (sp_streq(phase, CONTEXT_SELECTION_GENERAL)) {
			family = TOOL_SELECTION_GENERAL_FAMILY;
			why = "a request that names no subject, served by the coding core's surface";
		} else {
			family = TOOL_SELECTION_CODING_FAMILY;
			why = "a change to the working tree: the coding core";
		}

		return tool_selection_new(phase, family, names, why);
	}

	if (sp_streq(phase, CONTEXT_SELECTION_NORMATIVE) ||
	    sp_streq(phase, CONTEXT_SELECTION_MIXED_PREPASS))
		return tool_selection_new(phase, TOOL_SELECTION_NORMATIVE_FAMILY, names,
					  "a question about the bound standard: the normative "
					  "runtime");

	if (sp_streq(phase, CONTEXT_SELECTION_MIXED_QUESTION)) {
		family = TOOL_SELECTION_NORMATIVE_FAMILY;
		why = "both sides of a comparison: the normative runtime with its reading tools";
	} else {
		family = TOOL_SELECTION_GENERAL_FAMILY;
		why = "a turn in a standard-bound session: the normative runtime";
	}

	return tool_selection_new(phase, family, names, why);
}

/**
 * @brief Names the family a view belongs to.
 *
 * The MIXED post-check gets no tool. A coding turn is CODING, or GENERAL when
 * the request names no subject, and every tool of its view must be on the
 * coding core's surface. Any other turn is served by the normative runtime.
 * The external providers are kept only for a coding turn in one of
 * tool_selection_external_phases(), and then EXTERNAL joins the families.
 *
 * @param self        Selector.
 * @param phase       Selection phase.
 * @param view_names  Names of the tools in the view.
 * @param coding      The turn runs on the coding core.
 * @param external    Provider ids the turn's gateway admits; NULL for none.
 * @return The selection; NULL with a pending error.
 * @exception tool_selection_ToolContractError when a coding view holds a tool
 *            outside the coding family.
 */

struct tool_selection *
deterministic_tool_selector_select(struct deterministic_tool_selector *self, const char *phase,
				   const struct sp_strv *view_names, bool coding,
				   const struct sp_strv *external)
{
	struct tool_selection *selection = own(phase, view_names ? view_names : sp_strv_new(),
					       coding);
	struct tool_selection *out;

	if (!selection)
		return NULL;

	out = tool_selection_new(selection->phase, selection->family, selection->tools,
				 selection->reason);

	if (external && sp_set_has(tool_selection_external_phases(), phase) && coding)
		out->external = sp_strv_copy(external);

	sp_strv_push(out->families, selection->family);

	if (out->external->len)
		sp_strv_push(out->families, TOOL_SELECTION_EXTERNAL_FAMILY);

	return out;
}

/**
 * @brief Checks that every visible tool has a handler and that every argument
 *        it declares is read.
 *
 * The coding view is held to the core's own contract. Any other view is held
 * to the registry: a tool it does not hold would be advertised and fail.
 * Without a registry such a view is not checked.
 *
 * @param definitions  Vector of struct tool_definition *.
 * @param registry     Registry of the session; may be NULL.
 * @param coding       The view is the coding core's.
 * @return 0 when the view holds; -1 with a pending error.
 * @exception tool_selection_ToolContractError when the coding core refuses the
 *            view, or when a tool of another view is not registered.
 */

int tool_selection_check_contract(const struct sp_vec *definitions, struct tool_registry *registry,
				  bool coding)
{
	struct sp_strv *missing;
	size_t i;

	if (coding) {
		sp_val *surface = spv_list();

		for (i = 0; i < definitions->len; i++) {
			const struct tool_definition *item = static_cast<const struct tool_definition*>(definitions->items[i]);
			sp_val *function = spv_dict_of("name", spv_str(item->name), "parameters",
						       spv_copy(item->input_schema), NULL);

			spv_append(surface, spv_dict_of("type", spv_str("function"), "function",
							function, NULL));
		}

		if (dispatch_check_contract(surface) < 0) {
			const char *message;

			if (!sp_err_is(&Exception))
				return -1;

			message = sp_strdup(sp_err_msg());
			sp_err_clear();

			return SP_RAISE_INT(&tool_selection_ToolContractError, "%s", message);
		}

		return 0;
	}

	if (!registry)
		return 0;

	/*
	 * Registration is the handler check: the registry refuses a tool that
	 * is not a command and has no handler, so a registered tool can run.
	 */

	missing = sp_strv_new();

	for (i = 0; i < definitions->len; i++) {
		const struct tool_definition *item = static_cast<const struct tool_definition*>(definitions->items[i]);

		if (!tool_registry_get(registry, item->name, NULL)) {
			if (!sp_err_is(&KeyError))
				return -1;

			sp_err_clear();
			sp_strv_push(missing, sp_fmt("%s: not registered", item->name));
		}
	}

	if (missing->len)
		return SP_RAISE_INT(&tool_selection_ToolContractError, "%s",
				    sp_join("; ", missing));

	return 0;
}

/**
 * @brief Gives the selection phase of a request class.
 *
 * @param task_class   "IMPLEMENTATION", "GENERAL", "NORMATIVE" or "MIXED";
 *                     anything else reads as GENERAL.
 * @param mixed_phase  The phase of a MIXED pass, which then wins; NULL or ""
 *                     outside one.
 * @return The phase name.
 */

const char *tool_selection_phase_of(const char *task_class, const char *mixed_phase)
{
	if (!sp_empty(mixed_phase))
		return mixed_phase;

	if (sp_streq(task_class, "IMPLEMENTATION"))
		return CONTEXT_SELECTION_IMPLEMENTATION;

	if (sp_streq(task_class, "GENERAL"))
		return CONTEXT_SELECTION_GENERAL;

	if (sp_streq(task_class, "NORMATIVE"))
		return CONTEXT_SELECTION_NORMATIVE;

	if (sp_streq(task_class, "MIXED"))
		return CONTEXT_SELECTION_MIXED_QUESTION;

	return CONTEXT_SELECTION_GENERAL;
}
