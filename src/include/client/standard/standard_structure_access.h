/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Read-only access to the reviewed structures a person actually approved.
 *
 * Everything upstream proposes; a human disposes; this module hands back
 * what was disposed of, and nothing else. It never builds a definition, so
 * an unapproved candidate has no route through here, and it never fills a
 * gap, so a structure that describes half a word says so.
 *
 * A definition is served only while the evidence behind it still holds: the
 * corpus, layout and geometry it was approved against, the approval itself,
 * the evidence that approval recorded, and every normative link it accepted.
 * Any of those moving is a refusal with a name, never a quieter answer.
 */

#ifndef STANDARD_STANDARD_STRUCTURE_ACCESS_H
#define STANDARD_STANDARD_STRUCTURE_ACCESS_H

#include <common/sp.h>

struct standard_approval_store;
struct standard_semantic_store;
struct standard_store;
struct standard_structure_store;

/*
 * Machine-readable refusals. A caller that cannot have a structure is told
 * which fact stopped it, so it can decide rather than guess.
 */

/** No approved structure has that identity in this revision. */

#define STANDARD_STRUCTURE_ACCESS_STRUCTURE_NOT_FOUND "STRUCTURE_NOT_FOUND"

/** The revision has never had a geometry pass: a state, not a fault. */

#define STANDARD_STRUCTURE_ACCESS_NO_STRUCTURE_STORE "NO_STRUCTURE_STORE"

/** The candidate exists but no human approval currently covers it. */

#define STANDARD_STRUCTURE_ACCESS_STRUCTURE_NOT_APPROVED "STRUCTURE_NOT_APPROVED"

/** A store exists and no longer matches the inputs it was built from. */

#define STANDARD_STRUCTURE_ACCESS_STALE_SEMANTIC_STORE "STALE_SEMANTIC_STORE"

/** The approval was refused as stale, or no longer accepts a link it rests on. */

#define STANDARD_STRUCTURE_ACCESS_STALE_APPROVAL "STALE_APPROVAL"

/** What the reviewer was shown is not what the candidate is now. */

#define STANDARD_STRUCTURE_ACCESS_STALE_REVIEW_EVIDENCE "STALE_REVIEW_EVIDENCE"

/** The geometry the structure came from is gone. */

#define STANDARD_STRUCTURE_ACCESS_SOURCE_UNAVAILABLE "SOURCE_UNAVAILABLE"

/** More than one approved structure matches the identity asked for. */

#define STANDARD_STRUCTURE_ACCESS_AMBIGUOUS_STRUCTURE "AMBIGUOUS_STRUCTURE"

/** The identifier has the wrong shape or kind: the question cannot be asked that way. */

#define STANDARD_STRUCTURE_ACCESS_INVALID_DEFINITION_ID "INVALID_DEFINITION_ID"

/** The structure does not describe every word it covers, and a whole one was required. */

#define STANDARD_STRUCTURE_ACCESS_STRUCTURE_INCOMPLETE "STRUCTURE_INCOMPLETE"

/**
 * A refusal carrying the reason a caller should act on. Its payload is a
 * dict with "reason" (one of the constants above), "detail" (the message)
 * and "recovery" (a dict, empty when there is nothing to suggest).
 */

SP_EXC_DECLARE(StructureAccessError);

/**
 * @brief Raises a StructureAccessError.
 *
 * @param reason    One of the refusal constants.
 * @param detail    What happened; NULL or "" to use the reason as the message.
 * @param recovery  What the caller can do instead, a dict; may be NULL.
 * @return Always NULL, with the error pending.
 */

void *structure_access_error_new(const char *reason, const char *detail,
				 const sp_val *recovery);

/**
 * @brief A refusal as the data a caller is answered with.
 *
 * @param payload  Payload of a StructureAccessError, as sp_err_payload() gives it.
 * @return A dict with "error" and "detail", plus "recovery" when there is one.
 */

sp_val *structure_access_error_to_val(const sp_val *payload);

/** Optional arguments of standard_structure_access_get(). */

struct standard_structure_access_get_opts {
	const char *definition_id;		/**< "bfd-" and 16 hex digits */
	const char *source_candidate_id;	/**< "bit-" and 16 hex digits */
	bool require_structurally_complete;	/**< refuse a structure with an unresolved word */
	int64_t word_width;			/**< bits per word; 0 for the default width, 32 */
};

/** Serves persisted definitions, and only while their evidence holds. */

struct standard_structure_access {
	struct standard_store *store;
	struct standard_semantic_store *semantics;
	struct standard_approval_store *approvals;
	struct standard_structure_store *structures;
};

/**
 * @brief The structure access over a standard store.
 *
 * @param store  The standard store holding the revisions.
 * @return The access object.
 */

struct standard_structure_access *standard_structure_access_new(struct standard_store *store);

/**
 * @brief What can be asked for, by identity. No fields, no inference.
 *
 * @param self         The access object.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return A dict with "standard_id", "revision", "semantic_fingerprint",
 *         "approved_structure_count" and "structures", the approved
 *         structures ordered by definition id; NULL with a pending error on
 *         failure.
 * @exception StructureAccessError with NO_STRUCTURE_STORE or
 *            STALE_SEMANTIC_STORE when the stores cannot be read as current.
 */

sp_val *standard_structure_access_index(struct standard_structure_access *self,
					const char *standard_id, const char *revision);

/**
 * @brief One approved structure, rendered word by word and field by field.
 *
 * With neither identifier in opts, every definition matches, and more than
 * one is a refusal. Nothing is guessed at or matched by name: a refusal
 * carries what a valid identifier is and where to get one.
 *
 * @param self         The access object.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param opts         Which structure, and how strictly; NULL for the defaults.
 * @return The structure, a dict; NULL with a pending error on failure.
 * @exception StructureAccessError with the refusal constant that names the
 *            fact that stopped the request.
 */

sp_val *standard_structure_access_get(struct standard_structure_access *self,
				      const char *standard_id, const char *revision,
				      const struct standard_structure_access_get_opts *opts);

#endif
