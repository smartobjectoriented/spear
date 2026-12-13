/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Which family of tools a turn is offered: the family follows the phase, the
 * members follow the exposure policy, and every visible tool must be
 * executable with every argument it declares.
 */

#include "harness/tool_selection.h"

#include "sp.h"

#include "agent/dispatch.h"
#include "context/context_selection.h"
#include "harness/tool_registry.h"
#include "models/model_backend.h"

SP_EXC_DEFINE(tool_selection_ToolContractError, RuntimeError);

/**
 * @brief The deterministic selector; it holds no state.
 */

struct deterministic_tool_selector {
	int unused; /**< Keeps the struct non-empty. */
};

const struct sp_set *tool_selection_external_phases(void)
{
	static const struct sp_set *phases;

	if (!phases)
		phases = sp_set_of(CONTEXT_SELECTION_IMPLEMENTATION, CONTEXT_SELECTION_GENERAL,
				   CONTEXT_SELECTION_MIXED_IMPLEMENTATION, NULL);

	return phases;
}

const struct sp_strv *tool_selection_coding_tools(void)
{
	static const struct sp_strv *tools;

	if (!tools)
		tools = sp_strv_of("read_file", "search_files", "patch", "write_file",
				   "delete_file", "terminal", NULL);

	return tools;
}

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

sp_val *tool_selection_to_val(const struct tool_selection *self)
{
	sp_val *families = self->families->len ? spv_from_strv(self->families)
					       : spv_list_of(1, spv_str(self->family));

	return spv_dict_of("phase", spv_str(self->phase), "family", spv_str(self->family),
			   "tools", spv_from_strv(self->tools), "reason", spv_str(self->reason),
			   "families", families, "external_providers",
			   spv_from_strv(self->external), NULL);
}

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
			return sp_raise(&tool_selection_ToolContractError,
					"%s: tools outside the coding family: %s", phase,
					sp_join(", ", sp_set_sorted(stray)));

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

int tool_selection_check_contract(const struct sp_vec *definitions, struct tool_registry *registry,
				  bool coding)
{
	struct sp_strv *missing;
	size_t i;

	if (coding) {
		sp_val *surface = spv_list();

		for (i = 0; i < definitions->len; i++) {
			const struct tool_definition *item = definitions->items[i];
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
		const struct tool_definition *item = definitions->items[i];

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
