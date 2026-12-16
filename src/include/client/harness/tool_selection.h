/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Which family of tools a turn is offered, decided at the family level.
 *
 *   CODING      the coding core's surface: read_file, search_files, patch,
 *               write_file, delete_file, terminal, plus public web reads when
 *               network is enabled.
 *   NORMATIVE   the normative runtime's tools for a bound standard.
 *   GENERAL     a request that names no subject: served by the same surface
 *               as the runtime it runs on, with no family added for it.
 *
 * The members of a family are what the exposure policy selects; this module
 * names the family, checks that every tool in the view can be executed with
 * every argument it declares, and records the decision. The MIXED post-check
 * is offered no tool at all: its evidence providers belong to the
 * orchestrator. A phase is one of the CONTEXT_SELECTION_* phase names.
 */

#ifndef HARNESS_TOOL_SELECTION_H
#define HARNESS_TOOL_SELECTION_H

#include <common/sp.h>

class DeterministicToolSelector;
class ToolRegistry;
class ToolSelection;
class ToolSelector;

/** @brief Family of the coding core's surface. */

#define TOOL_SELECTION_CODING_FAMILY "CODING"

/** @brief Family of the normative runtime's tools. */

#define TOOL_SELECTION_NORMATIVE_FAMILY "NORMATIVE"

/** @brief Family of a request that names no subject. */

#define TOOL_SELECTION_GENERAL_FAMILY "GENERAL"

/** @brief Family of the external capabilities, reached through the gateway. */

#define TOOL_SELECTION_EXTERNAL_FAMILY "EXTERNAL"

/** @brief What stands for a family in the tool-less MIXED post-check. */

#define TOOL_SELECTION_EVIDENCE_PROVIDERS "ORCHESTRATOR_EVIDENCE_PROVIDERS"

/**
 * @brief A view holds a tool its family cannot execute. Derives from RuntimeError.
 */

SP_EXC_DECLARE(tool_selection_ToolContractError);

/**
 * @brief The family a turn was offered, and why.
 *
 * Immutable once built.
 */

class ToolSelection {
public:
	const char *phase;
	const char *family;
	Strv *tools; /**< Never NULL. */
	const char *reason;

	/**
	 * Every family the turn is offered: its own, and EXTERNAL when the
	 * workspace admits external capabilities for this phase. Never NULL;
	 * empty reads as the turn's own family alone.
	 */

	Strv *families;
	Strv *external; /**< Admitted provider ids; never NULL. */

	/**
	 * @brief Gives the phases an external family may join.
	 *
	 * Those that run on the coding core: IMPLEMENTATION, GENERAL and
	 * MIXED_IMPLEMENTATION. Nothing normative, and never the orchestrator's check.
	 *
	 * @return The shared set of phase names: do not modify it.
	 */

	static const Set *external_phases();

	/**
	 * @brief Gives the coding core's surface.
	 *
	 * "read_file", "search_files", "patch", "write_file", "delete_file" and
	 * "terminal".
	 *
	 * @return The shared list: do not modify it.
	 */

	static const Strv *coding_tools();

	/**
	 * @brief Gives the coding core's surface with the two web tools.
	 *
	 * ToolSelection::coding_tools() followed by "search_internet" and
	 * "fetch_url", which a session exposes only when it allows network.
	 *
	 * @return The shared list: do not modify it.
	 */

	static const Strv *web_coding_tools();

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

	static ToolSelection *create(const char *phase, const char *family,
					     const Strv *tools, const char *reason);

	/**
	 * @brief Gives the selection as the dict the trace records.
	 *
	 * @return {"phase", "family", "tools", "reason", "families",
	 *         "external_providers"}; "families" is the turn's own family alone
	 *         when none was recorded.
	 */

	sp_val *to_val() const;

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

	static int check_contract(const Vec *definitions, ToolRegistry *registry,
				  bool coding);

	/**
	 * @brief Gives the selection phase of a request class.
	 *
	 * @param task_class   "IMPLEMENTATION", "GENERAL", "NORMATIVE" or "MIXED";
	 *                     anything else reads as GENERAL.
	 * @param mixed_phase  The phase of a MIXED pass, which then wins; NULL or ""
	 *                     outside one.
	 * @return The phase name.
	 */

	static const char *phase_of(const char *task_class, const char *mixed_phase);
};

/**
 * @brief Anything that can name the family of a view.
 *
 * select() takes the phase, the names of the tools in the view, whether the
 * turn runs on the coding core, and the provider ids its gateway admits
 * (NULL for none); it returns the selection, or NULL with a pending error.
 */

class ToolSelector : public Object {
public:
	/**
	 * @brief Names the family of a view.
	 *
	 * @param phase       Phase of the turn.
	 * @param view_names  Names of the tools in the view.
	 * @param coding      Whether the turn runs on the coding core.
	 * @param external    Provider ids the gateway admits; NULL for none.
	 * @return The selection; NULL with a pending error.
	 */

	virtual ToolSelection *select(const char *phase, const Strv *view_names, bool coding,
				      const Strv *external) = 0;
};

/**
 * @brief The selector in use: the family follows the phase, the members
 *        follow the exposure policy. It holds no state of its own.
 */

/**
 * @brief The deterministic selector; it holds no state.
 */

class DeterministicToolSelector : public ToolSelector {
public:
	/**
	 * @brief Builds a deterministic selector.
	 *
	 * @return The selector.
	 */

	static DeterministicToolSelector *create();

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

	ToolSelection *select(const char *phase, const Strv *view_names, bool coding,
			      const Strv *external) override;
};

#endif
