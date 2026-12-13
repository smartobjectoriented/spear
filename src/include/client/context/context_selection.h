/* SPDX-License-Identifier: Apache-2.0 */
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
 * @brief Gives what each phase may be shown, by kind of source.
 *
 * @return A map from phase to the struct sp_set * of source type names it admits.
 */

const struct sp_map *context_selection_policy(void);

/**
 * @brief Gives the rule task classes each phase serves.
 *
 * @return A map from phase to the struct sp_set * of task class names.
 */

const struct sp_map *context_selection_rule_tasks(void);

/**
 * @brief Gives the task classes of a rule that names none.
 *
 * @return The set "implementation", "mixed".
 */

const struct sp_set *context_selection_default_rule_tasks(void);

/**
 * @brief Gives the default priority of a source type; higher is kept longer.
 *
 * @param type  Source type.
 * @return The priority, from 30 for session context to 100 for the request.
 */

int64_t context_selection_priority(enum source_type type);

/**
 * @brief Gives the phases that run on the coding core.
 *
 * @return The set IMPLEMENTATION, GENERAL, MIXED_IMPLEMENTATION.
 */

const struct sp_set *context_selection_coding_phases(void);

/**
 * @brief One piece of context that could be shown.
 */

struct candidate {
	const char *item_id;
	enum source_type source_type;
	const char *source_id;   /**< the file, store or record it comes from */
	const char *text;
	struct sp_strv *scope;   /**< kind, then its values */
	struct sp_set *tasks;    /**< rule task classes; NULL when none are stated */
	struct sp_strv *paths;   /**< path scope inside the workspace */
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

struct context_selection_decision {
	const char *item_id;
	const char *source_type;
	const char *source_id;
	const char *workspace;
	const char *reason;
	int64_t priority;
	int64_t chars;
	int64_t tokens;
	bool selected;
};

/**
 * @brief Allocates an empty decision.
 *
 * @return A zeroed decision.
 */

struct context_selection_decision *context_selection_decision_new(void);

/**
 * @brief Renders a decision for the trace.
 *
 * @param self  Decision.
 * @return A dict with the keys id, type, source, workspace, reason, priority,
 *         chars and tokens.
 */

sp_val *context_selection_decision_to_dict(const struct context_selection_decision *self);

/**
 * @brief The token budget optional context must fit.
 */

struct budget {
	int64_t window;
	int64_t output_reservation;
	int64_t mandatory_tokens;
};

/**
 * @brief Allocates an empty budget.
 *
 * @return A zeroed budget.
 */

struct budget *budget_new(void);

/**
 * @brief Gives what the budget leaves for optional context.
 *
 * @param self  Budget.
 * @return The window less the output reservation and the mandatory tokens,
 *         never below zero.
 */

int64_t budget_available(const struct budget *self);

/**
 * @brief What one phase is shown, with every decision that led to it.
 */

struct context_selection {
	const char *phase;
	const char *workspace;
	struct sp_vec *selected;  /**< struct candidate *, in candidate order */
	struct sp_vec *decisions; /**< struct context_selection_decision *, selected and rejected */
	const struct budget *budget; /**< NULL when the selection was not budgeted */
	struct sp_strv *dropped_for_budget;
	double elapsed_ms; /**< set by the caller that timed the selection */
};

/**
 * @brief Allocates an empty selection.
 *
 * @return A selection with empty collections and no budget.
 */

struct context_selection *context_selection_new(void);

/**
 * @brief Concatenates the text of the selected items of one bucket.
 *
 * @param self    Selection.
 * @param bucket  Bucket name.
 * @return The texts joined in selection order, "" when the bucket is empty.
 */

char *context_selection_text(const struct context_selection *self, const char *bucket);

/**
 * @brief Lists the identifiers of the selected items.
 *
 * @param self  Selection.
 * @return The identifiers, in selection order.
 */

struct sp_strv *context_selection_ids(const struct context_selection *self);

/**
 * @brief Lists the decisions that rejected a candidate.
 *
 * @param self  Selection.
 * @return The struct context_selection_decision * that are not selected.
 */

struct sp_vec *context_selection_rejected(const struct context_selection *self);

/**
 * @brief What any selection strategy provides.
 */

struct context_selector {
	/** Selects among candidates; request may be "" and budget NULL. */

	struct context_selection *(*select)(void *self, const struct workspace_context *workspace,
					    const char *phase, const struct sp_vec *candidates,
					    const char *request, const struct budget *budget);
	void *self;
};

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

const char *context_selection_primary_phase(const char *scope, bool bound);

/**
 * @brief Lists every phase a request may run.
 *
 * @param scope  Class of the request.
 * @param bound  Whether a standard is engaged.
 * @param write  Whether the request asks for a change.
 * @return The primary phase, followed for a MIXED change by the pre-pass and
 *         the implementation.
 */

struct sp_strv *context_selection_phases(const char *scope, bool bound, bool write);

/**
 * @brief Tells whether a phase runs on the coding core.
 *
 * @param phase  Phase.
 * @param bound  Whether a standard is engaged.
 * @return true for the MIXED implementation, and for any phase but the
 *         pre-pass when no standard is engaged.
 */

bool context_selection_runs_on_coding_core(const char *phase, bool bound);

/**
 * @brief Which standard a request concerns, or why none could be chosen.
 */

struct standard_choice {
	const struct workspace_context_standard *standard; /**< NULL when none is chosen */
	const char *reason;
	bool ambiguous;
};

/**
 * @brief Allocates an empty choice.
 *
 * @return A choice with no standard, not ambiguous.
 */

struct standard_choice *standard_choice_new(void);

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

struct standard_choice *context_selection_select_standard(const struct workspace_context *workspace,
							  const char *request, const char *phase);

/**
 * @brief Estimates the tokens of a text with the context engine's own estimate.
 *
 * @param text  Text to measure; NULL reads as "".
 * @return The conservative token count.
 */

int64_t context_selection_estimate_tokens(const char *text);

/**
 * @brief Lists the workspace paths a request names.
 *
 * Anything with a slash, or a file name with an extension, read off the
 * request's words; nothing is guessed.
 *
 * @param request  Text of the request; NULL reads as "".
 * @return The paths, first occurrences in order.
 */

struct sp_strv *context_selection_request_paths(const char *request);

/**
 * @brief The selection strategy that applies rules to declared metadata.
 */

struct deterministic_context_selector {
	int reserved; /**< the strategy keeps no state */
};

/**
 * @brief Creates the deterministic selector.
 *
 * @return The selector.
 */

struct deterministic_context_selector *deterministic_context_selector_new(void);

/**
 * @brief Selects the context one phase is shown.
 *
 * Candidates are rendered in the order given; priority decides only what a
 * tight budget drops, and mandatory items are never dropped.
 *
 * @param self        Selector.
 * @param workspace   Workspace of the session.
 * @param phase       Phase to select for.
 * @param candidates  struct candidate *, in rendering order.
 * @param request     Text of the request; NULL reads as "".
 * @param budget      Budget for optional items; NULL selects without one.
 * @return The selection; NULL with a pending error on failure.
 * @exception KeyError when the phase is unknown.
 */

struct context_selection *
deterministic_context_selector_select(struct deterministic_context_selector *self,
				      const struct workspace_context *workspace, const char *phase,
				      const struct sp_vec *candidates, const char *request,
				      const struct budget *budget);

/**
 * @brief Presents the deterministic selector through the selector interface.
 *
 * @param self  Selector.
 * @return The interface.
 */

struct context_selector *
deterministic_context_selector_as_selector(struct deterministic_context_selector *self);

#endif
