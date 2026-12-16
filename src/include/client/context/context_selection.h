/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Which context a turn is given, decided deterministically and recorded.
 *
 * Every piece of context that could be shown is a candidate saying what it
 * is, whose it is, which task classes it serves, which paths it concerns, its
 * priority and whether it is mandatory. Selection keeps a candidate only when
 * its type serves the phase, it belongs to the workspace or is explicitly
 * generic, its task classes include this one and its path scope matches a
 * path the request names; optional items are then dropped, lowest priority
 * first, until the selection fits the budget.
 *
 * Every decision carries its reason, and the selection is an audit record,
 * not something the model sees. Nothing here calls a model or an embedder.
 */

#ifndef CONTEXT_CONTEXT_SELECTION_H
#define CONTEXT_CONTEXT_SELECTION_H

#include <common/sp.h>

#include <client/context/workspace_context.h>

class Budget;
class ContextSelection;
class ContextSelectionDecision;
class ContextSelector;
class DeterministicContextSelector;
class StandardChoice;

/**
 * @brief What a candidate is.
 */

enum source_type {
	SOURCE_TYPE_USER_REQUEST,
	SOURCE_TYPE_SYSTEM_RUNTIME,
	SOURCE_TYPE_PROJECT_RULE,
	SOURCE_TYPE_PROJECT_METADATA,
	SOURCE_TYPE_BUILD_METADATA,
	SOURCE_TYPE_PROJECT_MEMORY,
	SOURCE_TYPE_PROJECT_SKILL,
	SOURCE_TYPE_STANDARD_BINDING,
	SOURCE_TYPE_NORMATIVE_CONSTRAINT_SET,
	SOURCE_TYPE_RETRIEVED_STANDARD,
	SOURCE_TYPE_RETRIEVED_CORPUS,
	SOURCE_TYPE_SESSION_CONTEXT,
	SOURCE_TYPE_EXTERNAL_CAPABILITY,
	SOURCE_TYPE_WORKSPACE_KNOWLEDGE,
};

/**
 * @brief Gives the recorded name of a source type.
 *
 * @param type  Source type.
 * @return Its upper-case value, e.g. "USER_REQUEST"; NULL for an unknown one.
 */

const char *source_type_str(enum source_type type);

/**
 * @brief Reads a source type from its recorded name.
 *
 * @param value  Recorded name.
 * @param out    Receives the source type.
 * @return false when the name is not a source type.
 */

bool source_type_parse(const char *value, enum source_type *out);

/**
 * The phases context is selected for. A MIXED request is selected three
 * times, once per pass; a MIXED question that asks for no change is read
 * against both sides.
 */

#define CONTEXT_SELECTION_IMPLEMENTATION "IMPLEMENTATION"
#define CONTEXT_SELECTION_GENERAL "GENERAL"
#define CONTEXT_SELECTION_NORMATIVE "NORMATIVE"
#define CONTEXT_SELECTION_MIXED_QUESTION "MIXED_QUESTION"
#define CONTEXT_SELECTION_MIXED_PREPASS "MIXED_PREPASS"
#define CONTEXT_SELECTION_MIXED_IMPLEMENTATION "MIXED_IMPLEMENTATION"
#define CONTEXT_SELECTION_MIXED_POSTCHECK "MIXED_POSTCHECK"

/**
 * Scope kinds. A candidate belongs to the workspace it was read from, to a
 * named project, to trees under a host directory, or to every workspace, the
 * last only when declared so. Anything else applies nowhere.
 */

#define CONTEXT_SELECTION_WORKSPACE "workspace"
#define CONTEXT_SELECTION_PROJECTS "projects"
#define CONTEXT_SELECTION_HOST_PATHS "host_paths"
#define CONTEXT_SELECTION_GENERIC "generic"
#define CONTEXT_SELECTION_NOWHERE "nowhere"

/**
 * @brief One piece of context that could be shown.
 */

struct candidate {
	const char *item_id;
	enum source_type source_type;
	const char *source_id;   /**< the file, store or record it comes from */
	const char *text;
	Strv *scope;   /**< kind, then its values */
	Set *tasks;    /**< rule task classes; NULL when none are stated */
	Strv *paths;   /**< path scope inside the workspace */
	sp_val *priority;        /**< int; NULL takes the source type's priority */
	bool mandatory;
	const char *bucket;       /**< where a renderer puts it */
	bool rendered_by_runtime; /**< recorded, injected by its own runtime */
};

/**
 * @brief Allocates a candidate with the default field values.
 *
 * @return A candidate scoped to the workspace, optional, with no task class,
 *         path, priority or bucket.
 */

struct candidate *candidate_new(void);

/**
 * @brief Gives the priority a candidate is ranked by.
 *
 * @param self  Candidate.
 * @return Its own priority when it states one, else its source type's.
 */

int64_t candidate_rank(const struct candidate *self);

/**
 * @brief Why one candidate was selected or rejected.
 */

class ContextSelectionDecision {
public:
	const char *item_id;
	const char *source_type;
	const char *source_id;
	const char *workspace;
	const char *reason;
	int64_t priority;
	int64_t chars;
	int64_t tokens;
	bool selected;

	/**
	 * @brief Allocates an empty decision.
	 *
	 * @return A zeroed decision.
	 */

	static ContextSelectionDecision *create();

	/**
	 * @brief Renders a decision for the trace.
	 *
	 * @return A dict with the keys id, type, source, workspace, reason, priority,
	 *         chars and tokens.
	 */

	sp_val *to_dict() const;
};

/**
 * @brief The token budget optional context must fit.
 */

class Budget {
public:
	int64_t window;
	int64_t output_reservation;
	int64_t mandatory_tokens;

	/**
	 * @brief Allocates an empty budget.
	 *
	 * @return A zeroed budget.
	 */

	static Budget *create();

	/**
	 * @brief Gives what the budget leaves for optional context.
	 *
	 * @return The window less the output reservation and the mandatory tokens,
	 *         never below zero.
	 */

	int64_t available() const;
};

/**
 * @brief What one phase is shown, with every decision that led to it.
 */

class ContextSelection {
public:
	const char *phase;
	const char *workspace;
	Vec *selected;  /**< struct candidate *, in candidate order */
	Vec *decisions; /**< ContextSelectionDecision *, selected and rejected */
	const Budget *budget; /**< NULL when the selection was not budgeted */
	Strv *dropped_for_budget;
	double elapsed_ms; /**< set by the caller that timed the selection */

	/**
	 * @brief Gives what each phase may be shown, by kind of source.
	 *
	 * @return A map from phase to the Set * of source type names it admits.
	 */

	static const Map *policy();

	/**
	 * @brief Gives the rule task classes each phase serves.
	 *
	 * @return A map from phase to the Set * of task class names.
	 */

	static const Map *rule_tasks();

	/**
	 * @brief Gives the task classes of a rule that names none.
	 *
	 * @return The set "implementation", "mixed".
	 */

	static const Set *default_rule_tasks();

	/**
	 * @brief Gives the default priority of a source type; higher is kept longer.
	 *
	 * @param type  Source type.
	 * @return The priority, from 30 for session context to 100 for the request.
	 */

	static int64_t priority(enum source_type type);

	/**
	 * @brief Gives the phases that run on the coding core.
	 *
	 * @return The set IMPLEMENTATION, GENERAL, MIXED_IMPLEMENTATION.
	 */

	static const Set *coding_phases();

	/**
	 * @brief Allocates an empty selection.
	 *
	 * @return A selection with empty collections and no budget.
	 */

	static ContextSelection *create();

	/**
	 * @brief Concatenates the text of the selected items of one bucket.
	 *
	 * @param bucket  Bucket name.
	 * @return The texts joined in selection order, "" when the bucket is empty.
	 */

	char *text(const char *bucket) const;

	/**
	 * @brief Lists the identifiers of the selected items.
	 *
	 * @return The identifiers, in selection order.
	 */

	Strv *ids() const;

	/**
	 * @brief Lists the decisions that rejected a candidate.
	 *
	 * @return The ContextSelectionDecision * that are not selected.
	 */

	Vec *rejected() const;

	/**
	 * @brief Gives the phase a request is selected for.
	 *
	 * Without an engaged standard every request runs on the coding core, and a
	 * request that names the document but no binding is a change like any other.
	 *
	 * @param scope  Class of the request: GENERAL, NORMATIVE, IMPLEMENTATION or MIXED.
	 * @param bound  Whether a standard is engaged.
	 * @return The phase.
	 */

	static const char *primary_phase(const char *scope, bool bound);

	/**
	 * @brief Lists every phase a request may run.
	 *
	 * @param scope  Class of the request.
	 * @param bound  Whether a standard is engaged.
	 * @param write  Whether the request asks for a change.
	 * @return The primary phase, followed for a MIXED change by the pre-pass and
	 *         the implementation.
	 */

	static Strv *phases(const char *scope, bool bound, bool write);

	/**
	 * @brief Tells whether a phase runs on the coding core.
	 *
	 * @param phase  Phase.
	 * @param bound  Whether a standard is engaged.
	 * @return true for the MIXED implementation, and for any phase but the
	 *         pre-pass when no standard is engaged.
	 */

	static bool runs_on_coding_core(const char *phase, bool bound);

	/**
	 * @brief Chooses the standard a request concerns, by what is written down only.
	 *
	 * A standard the request names, then the established binding, then the one
	 * standard the project declares. Two named standards are ambiguous, and so is
	 * a request naming none in a project that declares several with nothing
	 * bound. Selection never rebinds.
	 *
	 * @param workspace  Workspace of the session.
	 * @param request    Text of the request; NULL reads as "".
	 * @param phase      Phase the request is selected for.
	 * @return The choice and its reason.
	 */

	static StandardChoice *select_standard(const WorkspaceContext *workspace,
						       const char *request, const char *phase);

	/**
	 * @brief Estimates the tokens of a text with the context engine's own estimate.
	 *
	 * @param text  Text to measure; NULL reads as "".
	 * @return The conservative token count.
	 */

	static int64_t estimate_tokens(const char *text);

	/**
	 * @brief Lists the workspace paths a request names.
	 *
	 * Anything with a slash, or a file name with an extension, read off the
	 * request's words; nothing is guessed.
	 *
	 * @param request  Text of the request; NULL reads as "".
	 * @return The paths, first occurrences in order.
	 */

	static Strv *request_paths(const char *request);
};

/**
 * @brief What any selection strategy provides.
 */

class ContextSelector : public Object {
public:
	/**
	 * @brief Selects among candidates.
	 *
	 * @param workspace   Workspace of the session.
	 * @param phase       Phase to select for.
	 * @param candidates  struct candidate *.
	 * @param request     Text of the request; may be "".
	 * @param budget      Budget; may be NULL.
	 * @return The selection; NULL with a pending error.
	 */

	virtual ContextSelection *select(const WorkspaceContext *workspace, const char *phase,
					 const Vec *candidates, const char *request,
					 const Budget *budget) = 0;
};

/**
 * @brief Which standard a request concerns, or why none could be chosen.
 */

class StandardChoice {
public:
	const struct workspace_context_standard *standard; /**< NULL when none is chosen */
	const char *reason;
	bool ambiguous;

	/**
	 * @brief Allocates an empty choice.
	 *
	 * @return A choice with no standard, not ambiguous.
	 */

	static StandardChoice *create();
};

/**
 * @brief The selection strategy that applies rules to declared metadata.
 */

class DeterministicContextSelector : public ContextSelector {
public:
	/**
	 * @brief Creates the deterministic selector.
	 *
	 * @return The selector.
	 */

	static DeterministicContextSelector *create();

	/**
	 * @brief Selects the context one phase is shown.
	 *
	 * Candidates are rendered in the order given; priority decides only what a
	 * tight budget drops, and mandatory items are never dropped.
	 *
	 * @param workspace   Workspace of the session.
	 * @param phase       Phase to select for.
	 * @param candidates  struct candidate *, in rendering order.
	 * @param request     Text of the request; NULL reads as "".
	 * @param budget      Budget for optional items; NULL selects without one.
	 * @return The selection; NULL with a pending error on failure.
	 * @exception KeyError when the phase is unknown.
	 */

	ContextSelection *select(const WorkspaceContext *workspace, const char *phase,
				 const Vec *candidates, const char *request, const Budget *budget) override;
};

#endif
