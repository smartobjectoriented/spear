/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Private stores for human approvals and the semantic definitions they permit.
 *
 * Approvals live beside the geometry they judge; definitions live in their
 * own derived store. Both pin every upstream fingerprint, so an approval
 * recorded against other geometry, or a definition built on a corpus that
 * has since moved, fails closed rather than being read as current.
 */

#ifndef STANDARD_STANDARD_SEMANTIC_STORE_H
#define STANDARD_STANDARD_SEMANTIC_STORE_H

#include <common/sp.h>

struct standard_approval_history;
struct standard_bitfield_approval;
struct standard_semantic_set;
struct standard_store;
struct standard_structure_store;

/** The active approvals of a revision, inside its structures directory. */

#define STANDARD_SEMANTIC_STORE_APPROVALS_FILE "approvals.json"

/** Directory of a revision's semantic definitions. */

#define STANDARD_SEMANTIC_STORE_SEMANTIC_DIRECTORY "semantic-structures"

/** The definitions, inside that directory. */

#define STANDARD_SEMANTIC_STORE_SEMANTIC_FILE "definitions.json"

/** The manifest describing the definitions; written last. */

#define STANDARD_SEMANTIC_STORE_MANIFEST_FILE "manifest.json"

/**
 * @brief Who is approving, taken from the local session, never from a file.
 *
 * The first non-blank of: the explicit name, SPEAR_OPERATOR, USER, the
 * login name of the process.
 *
 * @param explicit_name  Name given on the command line; may be NULL.
 * @return The identity, stripped; NULL with a pending error on failure.
 * @exception StandardSemanticError when no identity is configured, or the
 *            identity is an assistant's.
 */

char *standard_semantic_store_operator_identity(const char *explicit_name);

/**
 * @brief The normative packed-slot placement, as promotion will compute it.
 *
 * Approval counting, promotion and serving must agree about what a reviewer
 * was shown, and this is the one place each of them asks. A corpus that
 * cannot be loaded places nothing.
 *
 * @param store        The standard store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param bitfield     The bitfield candidate, as the structure file holds it.
 * @param table        The table the candidate was read from, in the same form.
 * @return Placements by cell id; values: struct standard_packed_slot *.
 *         Empty when there are none; NULL with a pending error on failure.
 */

struct sp_map *standard_semantic_store_packed_slots(struct standard_store *store,
						    const char *standard_id,
						    const char *revision, const sp_val *bitfield,
						    const sp_val *table);

/** Optional arguments of standard_approval_store_approve(). */

struct standard_approval_store_approve_opts {
	const char *reviewer;			/**< explicit operator identity */
	const char *packet_identity;
	const char *notes;
	const struct sp_strv *accept_links;	/**< fingerprints of the links accepted */
	const struct sp_strv *decline_links;	/**< fingerprints of the links declined */
	const struct sp_map *link_roles;	/**< link fingerprint -> role (const char *) */
};

/** Human decisions about bitfield candidates, kept with the geometry. */

struct standard_approval_store {
	struct standard_store *store;
	struct standard_structure_store *structures;
	struct standard_approval_history *history;
};

/**
 * @brief The approval store over a standard store.
 *
 * @param store  The standard store holding the revisions.
 * @return The approval store.
 */

struct standard_approval_store *standard_approval_store_new(struct standard_store *store);

/**
 * @brief Path of a revision's approvals file.
 *
 * @param self         The approval store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The path; NULL with a pending error on failure.
 * @exception StandardStructureError when the structures directory is unsafe.
 * @exception StandardStoreError when the revision's path is invalid.
 */

char *standard_approval_store_path(struct standard_approval_store *self,
				   const char *standard_id, const char *revision);

/**
 * @brief The usable approvals of a revision, and the ones refused.
 *
 * An approval is refused when it is malformed, names no known candidate, or
 * was recorded against other geometry.
 *
 * @param self         The approval store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param accepted     Receives the usable approvals by candidate id; values:
 *                     struct standard_bitfield_approval *. May be NULL.
 * @param refused      Receives a list of dicts with "candidate_id", "reason"
 *                     and "detail". May be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardSemanticError when the approvals file is unreadable or malformed.
 * @exception StandardStructureError when the structures cannot be loaded.
 * @exception StandardStoreError when the active corpus fails its check.
 */

int standard_approval_store_load(struct standard_approval_store *self, const char *standard_id,
				 const char *revision, struct sp_map **accepted,
				 sp_val **refused);

/**
 * @brief The links a candidate offers right now, read from the live data.
 *
 * @param self          The approval store.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Bitfield candidate.
 * @return Links by target cell id; values: struct standard_normative_range_link *.
 *         Empty when the candidate is unknown or offers none; NULL with a
 *         pending error on failure.
 * @exception StandardSemanticError when the stored geometry does not reproduce.
 * @exception StandardStructureError when the structures cannot be loaded.
 * @exception StandardStoreError when the active corpus fails its check.
 */

struct sp_map *standard_approval_store_normative_links(struct standard_approval_store *self,
						       const char *standard_id,
						       const char *revision,
						       const char *candidate_id);

/**
 * @brief Records one human decision, stamped with the live fingerprint.
 *
 * The decision is appended to the history before it becomes the active
 * approval: a decision logged but not yet active loses nothing, while an
 * active approval no decision records is the hole the log exists to close.
 * Repeating the active decision unchanged is refused.
 *
 * @param self          The approval store.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Bitfield candidate being judged.
 * @param verdict       The reviewer's verdict.
 * @param span_roles    One role per field candidate the diagram shows.
 * @param opts          Optional arguments; NULL for none.
 * @return The approval now active, carrying its event id; NULL with a
 *         pending error on failure.
 * @exception StandardSemanticError when the candidate or its table is
 *            unknown, the roles do not match the field candidates, a link
 *            is unknown, undecided or decided both ways, the operator
 *            identity is unusable, or the decision is already recorded.
 * @exception StandardApprovalHistoryError when the history cannot be trusted.
 * @exception StandardStructureError when the structures cannot be loaded.
 * @exception StandardStoreError when the active corpus fails its check.
 */

struct standard_bitfield_approval *standard_approval_store_approve(
	struct standard_approval_store *self, const char *standard_id, const char *revision,
	const char *candidate_id, const char *verdict, const struct sp_strv *span_roles,
	const struct standard_approval_store_approve_opts *opts);

/**
 * @brief Carries approvals taken before the history log into it, unchanged.
 *
 * Each becomes one initial event holding the decision exactly as it was
 * recorded. The active row then names its event, so the pointer from what
 * governs to what was decided is written down rather than inferred.
 *
 * @param self         The approval store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param dry_run      Only report what would be done; nothing is written.
 * @return A list with one dict per event carried: "candidate_id",
 *         "event_id", "event_type", "verdict", "roles", "reviewer",
 *         "approved_at", "review_evidence_fingerprint" and
 *         "evidence_status". NULL with a pending error on failure.
 * @exception StandardSemanticError when the history is inconsistent with
 *            the active approvals, or the approvals cannot be read.
 * @exception StandardApprovalHistoryError when the history cannot be trusted.
 * @exception StandardStructureError when the structures cannot be loaded.
 */

sp_val *standard_approval_store_migrate_history(struct standard_approval_store *self,
						const char *standard_id, const char *revision,
						bool dry_run);

/** Summary of the stored semantic definitions and of what they were built from. */

struct standard_semantic_manifest {
	int64_t schema_version;
	const char *standard_id;
	const char *revision;
	const char *corpus_fingerprint;
	const char *layout_fingerprint;
	const char *structure_fingerprint;
	const char *semantic_model_version;
	int64_t approved_candidate_count;
	int64_t bitfield_definition_count;
	int64_t field_definition_count;
	int64_t packet_definition_count;
	int64_t blocked_count;
	const char *semantic_fingerprint;
	const char *created_at;
};

/**
 * @brief An empty manifest.
 *
 * @return A manifest with every field zero or NULL.
 */

struct standard_semantic_manifest *standard_semantic_manifest_new(void);

/**
 * @brief The manifest as it is stored.
 *
 * @param self  The manifest.
 * @return A dict with one entry per field, in declaration order.
 */

sp_val *standard_semantic_manifest_to_val(const struct standard_semantic_manifest *self);

/**
 * @brief Reads a stored manifest.
 *
 * @param raw  A dict with one entry per field.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardSemanticError when raw is not a dict or lacks a field.
 */

struct standard_semantic_manifest *standard_semantic_manifest_from_val(const sp_val *raw);

/**
 * @brief Summarises a set of definitions, pinning what it was built from.
 *
 * @param semantics              The definitions.
 * @param standard_id            Standard identifier.
 * @param revision               Revision label.
 * @param corpus_fingerprint     Fingerprint of the corpus they were built on.
 * @param layout_fingerprint     Fingerprint of the layout.
 * @param structure_fingerprint  Fingerprint of the geometry.
 * @param approved               Number of approved candidates.
 * @param created_at             Creation time; NULL for the current UTC time, to the second.
 * @return The manifest.
 */

struct standard_semantic_manifest *standard_semantic_store_build_semantic_manifest(
	const struct standard_semantic_set *semantics, const char *standard_id,
	const char *revision, const char *corpus_fingerprint, const char *layout_fingerprint,
	const char *structure_fingerprint, int64_t approved, const char *created_at);

/** The derived semantic definitions, private and fail-closed. */

struct standard_semantic_store {
	struct standard_store *store;
	struct standard_structure_store *structures;
};

/**
 * @brief The semantic store over a standard store.
 *
 * @param store  The standard store holding the revisions.
 * @return The semantic store.
 */

struct standard_semantic_store *standard_semantic_store_new(struct standard_store *store);

/**
 * @brief The definitions directory of one revision.
 *
 * @param self         The semantic store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param create       Create the directory, private to its owner, when absent.
 * @return The path; NULL with a pending error on failure.
 * @exception StandardSemanticError when the path is a symlink or leaves its revision.
 * @exception StandardStoreError when the revision's path is invalid.
 */

char *standard_semantic_store_directory(struct standard_semantic_store *self,
					const char *standard_id, const char *revision,
					bool create);

/**
 * @brief Writes a set of definitions, but only if its manifest is true of it.
 *
 * @param self       The semantic store.
 * @param manifest   Manifest of the definitions.
 * @param semantics  The definitions.
 * @return The directory written to; NULL with a pending error on failure.
 * @exception StandardSemanticError when a fingerprint is not a lowercase
 *            SHA-256, the manifest does not describe the definitions, or
 *            they were built against other geometry.
 * @exception StandardStructureError when the structures cannot be loaded.
 */

char *standard_semantic_store_save(struct standard_semantic_store *self,
				   const struct standard_semantic_manifest *manifest,
				   const struct standard_semantic_set *semantics);

/**
 * @brief Loads definitions, refusing any whose inputs have moved.
 *
 * @param self         The semantic store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param manifest     Receives the manifest; may be NULL.
 * @param payload      Receives the stored definitions, a dict; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardSemanticError when the revision has no definitions
 *            ("no semantic definitions for this revision"), or they are
 *            unreadable or stale against the corpus, layout or geometry.
 * @exception StandardStructureError when the structures cannot be loaded.
 * @exception StandardStoreError when the active corpus fails its check.
 */

int standard_semantic_store_load(struct standard_semantic_store *self, const char *standard_id,
				 const char *revision,
				 struct standard_semantic_manifest **manifest,
				 sp_val **payload);

/**
 * @brief Whether the definitions of a revision can be used.
 *
 * @param self         The semantic store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return "READY", or "UNAVAILABLE (" the reason ")"; NULL with a pending
 *         error when the load fails in a way that is not a refusal.
 */

char *standard_semantic_store_state(struct standard_semantic_store *self,
				    const char *standard_id, const char *revision);

#endif
