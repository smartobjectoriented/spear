/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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
 * @brief Gives the phases an external family may join.
 *
 * Those that run on the coding core: IMPLEMENTATION, GENERAL and
 * MIXED_IMPLEMENTATION. Nothing normative, and never the orchestrator's check.
 *
 * @return The shared set of phase names: do not modify it.
 */

const Set *ToolSelection::external_phases()
{
	static const Set *phases;

	if (!phases)
		phases = Set::of(CONTEXT_SELECTION_IMPLEMENTATION, CONTEXT_SELECTION_GENERAL,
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

const Strv *ToolSelection::coding_tools()
{
	static const Strv *tools;

	if (!tools)
		tools = Strv::of("read_file", "search_files", "patch", "write_file",
				   "delete_file", "terminal", NULL);

	return tools;
}

/**
 * @brief Gives the coding core's surface with the two web tools.
 *
 * ToolSelection::coding_tools() followed by "search_internet" and
 * "fetch_url", which a session exposes only when it allows network.
 *
 * @return The shared list: do not modify it.
 */

const Strv *ToolSelection::web_coding_tools()
{
	static const Strv *tools;

	if (!tools) {
		Strv *built = (ToolSelection::coding_tools())->copy();

		built->push("search_internet");
		built->push("fetch_url");
		built->push("browser_list");
		built->push("browser_call");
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

ToolSelection *ToolSelection::create(const char *phase, const char *family,
					     const Strv *tools, const char *reason)
{
	ToolSelection *self = SP_NEW(ToolSelection);

	self->phase = phase;
	self->family = family;
	self->tools = tools ? tools->copy() : Strv::create();
	self->reason = reason;
	self->families = Strv::create();
	self->external = Strv::create();

	return self;
}

/**
 * @brief Gives the selection as the dict the trace records.
 *
 * @return {"phase", "family", "tools", "reason", "families",
 *         "external_providers"}; "families" is the turn's own family alone
 *         when none was recorded.
 */

sp_val *ToolSelection::to_val() const
{
	sp_val *families = this->families->len ? spv_from_strv(this->families)
					       : spv_list_of(1, spv_str(this->family));

	return spv_dict_of("phase", spv_str(this->phase), "family", spv_str(this->family),
			   "tools", spv_from_strv(this->tools), "reason", spv_str(this->reason),
			   "families", families, "external_providers",
			   spv_from_strv(this->external), NULL);
}

/**
 * @brief Builds a deterministic selector.
 *
 * @return The selector.
 */

DeterministicToolSelector *DeterministicToolSelector::create()
{
	return new DeterministicToolSelector();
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

static ToolSelection *own(const char *phase, const Strv *names, bool coding)
{
	const char *family;
	const char *why;

	if (sp_streq(phase, CONTEXT_SELECTION_MIXED_POSTCHECK))
		return ToolSelection::create(phase, TOOL_SELECTION_EVIDENCE_PROVIDERS, NULL,
					  "tool-less adjudication; the evidence providers belong "
					  "to the orchestrator");

	if (coding) {
		/*
		 * The web pair belongs to the coding core when the session
		 * exposes it. A name outside both is a contract failure.
		 */

		Set *stray = (Set::from_strv(names))->difference(Set::from_strv(ToolSelection::web_coding_tools()));

		if (Set::len(stray))
			return static_cast<ToolSelection*>(sp_raise(&tool_selection_ToolContractError,
					"%s: tools outside the coding family: %s", phase,
					sp_join(", ", stray->sorted())));

		if (sp_streq(phase, CONTEXT_SELECTION_GENERAL)) {
			family = TOOL_SELECTION_GENERAL_FAMILY;
			why = "a request that names no subject, served by the coding core's surface";
		} else {
			family = TOOL_SELECTION_CODING_FAMILY;
			why = "a change to the working tree: the coding core";
		}

		return ToolSelection::create(phase, family, names, why);
	}

	if (sp_streq(phase, CONTEXT_SELECTION_NORMATIVE) ||
	    sp_streq(phase, CONTEXT_SELECTION_MIXED_PREPASS))
		return ToolSelection::create(phase, TOOL_SELECTION_NORMATIVE_FAMILY, names,
					  "a question about the bound standard: the normative "
					  "runtime");

	if (sp_streq(phase, CONTEXT_SELECTION_MIXED_QUESTION)) {
		family = TOOL_SELECTION_NORMATIVE_FAMILY;
		why = "both sides of a comparison: the normative runtime with its reading tools";
	} else {
		family = TOOL_SELECTION_GENERAL_FAMILY;
		why = "a turn in a standard-bound session: the normative runtime";
	}

	return ToolSelection::create(phase, family, names, why);
}

/**
 * @brief Names the family a view belongs to.
 *
 * The MIXED post-check gets no tool. A coding turn is CODING, or GENERAL when
 * the request names no subject, and every tool of its view must be on the
 * coding core's surface. Any other turn is served by the normative runtime.
 * The external providers are kept only for a coding turn in one of
 * ToolSelection::external_phases(), and then EXTERNAL joins the families.
 *
 * @param phase       Selection phase.
 * @param view_names  Names of the tools in the view.
 * @param coding      The turn runs on the coding core.
 * @param external    Provider ids the turn's gateway admits; NULL for none.
 * @return The selection; NULL with a pending error.
 * @exception tool_selection_ToolContractError when a coding view holds a tool
 *            outside the coding family.
 */

ToolSelection *DeterministicToolSelector::select(const char *phase, const Strv *view_names,
						 bool coding, const Strv *external)
{
	ToolSelection *selection = own(phase, view_names ? view_names : Strv::create(),
					       coding);
	ToolSelection *out;

	if (!selection)
		return NULL;

	out = ToolSelection::create(selection->phase, selection->family, selection->tools,
				 selection->reason);

	if (external && Set::has(ToolSelection::external_phases(), phase) && coding)
		out->external = external->copy();

	out->families->push(selection->family);

	if (out->external->len)
		out->families->push(TOOL_SELECTION_EXTERNAL_FAMILY);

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
 * @param definitions  Vector of ToolDefinition *.
 * @param registry     Registry of the session; may be NULL.
 * @param coding       The view is the coding core's.
 * @return 0 when the view holds; -1 with a pending error.
 * @exception tool_selection_ToolContractError when the coding core refuses the
 *            view, or when a tool of another view is not registered.
 */

int ToolSelection::check_contract(const Vec *definitions, ToolRegistry *registry,
				  bool coding)
{
	Strv *missing;
	size_t i;

	if (coding) {
		sp_val *surface = spv_list();

		for (i = 0; i < definitions->len; i++) {
			const ToolDefinition *item = static_cast<const ToolDefinition*>(definitions->items[i]);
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

	missing = Strv::create();

	for (i = 0; i < definitions->len; i++) {
		const ToolDefinition *item = static_cast<const ToolDefinition*>(definitions->items[i]);

		if (!registry->get(item->name, NULL)) {
			if (!sp_err_is(&KeyError))
				return -1;

			sp_err_clear();
			missing->push(sp_fmt("%s: not registered", item->name));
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

const char *ToolSelection::phase_of(const char *task_class, const char *mixed_phase)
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
