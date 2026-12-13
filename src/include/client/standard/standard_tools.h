/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Read-only model tools scoped to the operator-pinned standard bindings.
 *
 * Four tools (search, fetch, cite, get_structure) answer from the standards
 * a task is bound to and from nothing else. A request that cannot be made is
 * handed back as data the model can act on, and a source id is honoured only
 * during the turn that retrieved it.
 */

#ifndef STANDARD_STANDARD_TOOLS_H
#define STANDARD_STANDARD_TOOLS_H

#include <common/sp.h>

struct standard_store;
struct standard_retrieval;
struct standard_structure_access;
struct local_standard_embedder;
struct tool_registry;
struct tool_execution_context;
struct tool_handler_result;

/**
 * @brief Refusal reason: the identifier is not a canonical source id.
 *
 * A request that cannot be made this way, as opposed to one this revision
 * has no answer for: the second is evidence about the standard, the first
 * only about the caller.
 */

#define STANDARD_TOOLS_INVALID_SOURCE_ID "INVALID_SOURCE_ID"

/**
 * @brief Refusal reason: a well formed handle that this turn never issued.
 */

#define STANDARD_TOOLS_STALE_EVIDENCE_HANDLE "STALE_EVIDENCE_HANDLE"

/**
 * @brief Refusal reason: no unit of this revision has that source id.
 */

#define STANDARD_TOOLS_SOURCE_NOT_FOUND "SOURCE_NOT_FOUND"

/**
 * @brief Refusal reason: the query or its limit cannot be searched with.
 */

#define STANDARD_TOOLS_INVALID_QUERY "INVALID_QUERY"

/**
 * @brief A deployment asked for something this build cannot give it.
 *
 * Derives from RuntimeError.
 */

SP_EXC_DECLARE(StandardConfigurationError);

/**
 * @brief A refusal the caller is meant to read and act on, not an outage.
 *
 * Derives from RuntimeError. The message is the detail. The payload is a
 * dict with "reason" (one of the STANDARD_TOOLS_* reasons), "detail" (the
 * reason again when none was given) and "recovery" (a dict, possibly empty).
 */

SP_EXC_DECLARE(StandardToolRefusal);

/**
 * @brief Serves the four standard tools over one store.
 */

struct standard_tool_service {
	struct standard_store *store;                 /**< Store the bindings name. */
	struct standard_retrieval *retrieval;         /**< Search, fetch and cite. */
	struct standard_structure_access *structures; /**< Approved structures. */
};

/**
 * @brief Gives the names of the model tools this module registers.
 *
 * @return The set "standard.search", "standard.fetch", "standard.cite" and
 *         "standard.get_structure"; it must not be modified.
 */

const struct sp_set *standard_tools_standard_tool_names(void);

/**
 * @brief Raises a StandardToolRefusal with its payload.
 *
 * @param reason    One of the STANDARD_TOOLS_* refusal reasons.
 * @param detail    What to tell the caller; NULL or "" repeats the reason.
 * @param recovery  Dict saying how to proceed; NULL for none.
 * @return Always NULL, with the refusal pending.
 * @exception StandardToolRefusal always.
 * @exception ValueError when `recovery` is neither NULL nor a dict.
 */

void *standard_tool_refusal_raise(const char *reason, const char *detail,
				  const sp_val *recovery);

/**
 * @brief Gives a refusal as the data the model is handed.
 *
 * @param payload  Payload of a StandardToolRefusal (sp_err_payload()).
 * @return Dict with "error" and "detail", and "recovery" when there is one.
 */

sp_val *standard_tool_refusal_to_dict(const sp_val *payload);

/**
 * @brief Decides the retrieval mode of one search.
 *
 * SPEAR_STANDARD_RETRIEVAL_MODE wins, so one session can try another mode
 * without rewriting what the document records; else the document's own
 * mode; else "hybrid". An exported-but-empty variable counts as unset. A
 * misspelled one is an error: falling back to hybrid would quietly
 * re-enable the fusion the variable was typed to switch off.
 *
 * @param declared  Mode the bound document records; NULL or "" for none.
 * @return The variable's mode in lower case, else `declared` as given, else
 *         "hybrid"; NULL with a pending error.
 * @exception StandardConfigurationError when the variable is set to
 *            something that is not a retrieval mode.
 */

const char *standard_tools_configured_mode(const char *declared);

/**
 * @brief Renders one fetched unit as the model is shown it, by priority.
 *
 * The text that was asked for comes first and comes whole; its citation
 * follows; parent, table rows, neighbours and cross-references get what is
 * left and are dropped before they could push the text out. A text that
 * does not fit is cut with a visible marker naming the offset to resume at.
 * The structured result itself is unchanged.
 *
 * @param fetched      Structured fetch result (dict with "unit", "citation"
 *                     and the optional context lists).
 * @param budget       Characters the rendering may take.
 * @param text_offset  Character of the unit's text to resume at; 0 for the
 *                     start. Clamped to the text.
 * @return The rendering.
 */

char *standard_tools_render_fetch_for_model(const sp_val *fetched, int64_t budget,
					    int64_t text_offset);

/**
 * @brief Cuts a fetch result back to the part the model was actually shown.
 *
 * The guards read evidence as structured units while the model reads the
 * rendering. This gives the structured result reduced to that rendering:
 * the unit's text as far as it was shown, and the parent, rows, neighbours
 * and cross-references the rendering kept, each with its preview.
 *
 * @param fetched   Structured fetch result (dict).
 * @param rendered  What standard_tools_render_fetch_for_model() gave for it.
 * @return A new dict; `fetched` is left as it was.
 */

sp_val *standard_tools_shown_fetch(const sp_val *fetched, const char *rendered);

/**
 * @brief Declares the four standard tools.
 *
 * @return Vector of `struct tool_spec *`: search, fetch, get_structure and
 *         cite, in that order.
 */

struct sp_vec *standard_tools_standard_tool_specs(void);

/**
 * @brief Creates the service of one store.
 *
 * @param store     Store the bindings name.
 * @param embedder  Query embedder for vector retrieval; NULL takes the
 *                  locally configured one, and none at all when that cannot
 *                  be built.
 * @return The service.
 */

struct standard_tool_service *standard_tool_service_new(struct standard_store *store,
							struct local_standard_embedder *embedder);

/**
 * @brief Handles `standard.search`.
 *
 * Searches the standard the arguments name, or every bound standard with
 * their results alternating by rank. The answer is kept in the turn's cache
 * under the query and the retrieval fingerprints, and served from it.
 *
 * @param self       The service.
 * @param context    Execution context; its metadata carries the binding.
 * @param arguments  Dict with "query" and the optional "section", "limit",
 *                   "standard_id" and "revision".
 * @return The result, whose text is the JSON answer; NULL with a pending
 *         error on failure.
 * @exception StandardToolRefusal for an empty query, a limit that is not a
 *            whole number, or a query the retrieval rejects.
 * @exception PermissionError when no standard is bound, the arguments name
 *            one that is not, or a binding no longer matches the store.
 * @exception StandardConfigurationError when the retrieval mode cannot be
 *            decided.
 */

struct tool_handler_result *standard_tool_service_search(struct standard_tool_service *self,
							 struct tool_execution_context *context,
							 const sp_val *arguments);

/**
 * @brief Handles `standard.fetch`.
 *
 * Reads one canonical source unit with its parent and neighbours; a table
 * caption also gets the row units beside it. The result's text is the whole
 * structured answer, its model text the bounded rendering.
 *
 * @param self       The service.
 * @param context    Execution context; its metadata carries the binding.
 * @param arguments  Dict with "source_id" and the optional "include_parent",
 *                   "text_offset", "standard_id" and "revision".
 * @return The result; NULL with a pending error on failure.
 * @exception StandardToolRefusal for a malformed source id or text offset,
 *            one this turn did not retrieve, or one this revision does not
 *            hold.
 * @exception PermissionError when no standard is bound or a binding no
 *            longer matches the store.
 */

struct tool_handler_result *standard_tool_service_fetch(struct standard_tool_service *self,
							struct tool_execution_context *context,
							const sp_val *arguments);

/**
 * @brief Handles `standard.cite`.
 *
 * Gives citation metadata only, and only for a handle this turn retrieved:
 * the section and the page are what it takes to cite a clause never read.
 *
 * @param self       The service.
 * @param context    Execution context; its metadata carries the binding.
 * @param arguments  Dict with "source_id" and the optional "standard_id"
 *                   and "revision".
 * @return The result; NULL with a pending error on failure.
 * @exception StandardToolRefusal for a malformed source id, one this turn
 *            did not retrieve, or one this revision does not hold.
 * @exception PermissionError when no standard is bound or a binding no
 *            longer matches the store.
 */

struct tool_handler_result *standard_tool_service_cite(struct standard_tool_service *self,
						       struct tool_execution_context *context,
						       const sp_val *arguments);

/**
 * @brief Handles `standard.get_structure`.
 *
 * Without identifiers, lists every approved structure; with one, hands back
 * that reviewed structure. A structure that cannot be given comes back as a
 * result carrying the named reason, not as an error.
 *
 * @param self       The service.
 * @param context    Execution context; its metadata carries the binding.
 * @param arguments  Dict with the optional "definition_id",
 *                   "source_candidate_id", "require_structurally_complete",
 *                   "standard_id" and "revision".
 * @return The result; NULL with a pending error on failure.
 * @exception PermissionError when no standard is bound or a binding no
 *            longer matches the store.
 */

struct tool_handler_result *
standard_tool_service_get_structure(struct standard_tool_service *self,
				    struct tool_execution_context *context,
				    const sp_val *arguments);

/**
 * @brief Registers the four tools with their handlers.
 *
 * Each handler is wrapped so that a StandardToolRefusal comes back as a
 * result, and so that every source id a result shows is recorded as issued
 * during this turn.
 *
 * @param self      The service.
 * @param registry  Registry to add the tools to.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when one of the tools is already registered.
 */

int standard_tool_service_register(struct standard_tool_service *self,
				   struct tool_registry *registry);

#endif
