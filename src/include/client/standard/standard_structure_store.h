/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Private store for derived table geometry, kept beside the canonical corpus.
 *
 * Structures are derived, never authoritative. The store pins the corpus and
 * layout fingerprints they were built from, so a structure set that no longer
 * matches the corpus fails closed instead of being read as current.
 */

#ifndef STANDARD_STANDARD_STRUCTURE_STORE_H
#define STANDARD_STANDARD_STRUCTURE_STORE_H

#include <common/sp.h>

struct standard_store;
struct standard_structure_set;

/** The structure set of a revision, inside its structures directory. */

#define STANDARD_STRUCTURE_STORE_STRUCTURE_FILE "structures.json"

/** The manifest describing that structure set; written last. */

#define STANDARD_STRUCTURE_STORE_MANIFEST_FILE "manifest.json"

/**
 * @brief Summary of a stored structure set and of what it was derived from.
 *
 * The three fingerprints say which corpus and layout the structures
 * describe, so a later read can tell whether they still describe the
 * current ones.
 */

struct standard_structure_manifest {
	int64_t schema_version;
	const char *standard_id;
	const char *revision;
	const char *corpus_fingerprint;
	const char *layout_fingerprint;
	const char *extractor_version;
	const char *structure_extractor_version;
	int64_t table_count;
	int64_t bitfield_count;
	int64_t continuation_count;
	int64_t warning_count;
	int64_t auto_geometry_ok;	/**< tables whose geometry needed no review */
	int64_t needs_review;
	int64_t rejected_geometry;
	const char *structure_fingerprint;
	const char *created_at;
};

/**
 * @brief An empty manifest.
 *
 * @return A manifest with every field zero or NULL.
 */

struct standard_structure_manifest *standard_structure_manifest_new(void);

/**
 * @brief The manifest as it is stored.
 *
 * @param self  The manifest.
 * @return A dict with one entry per field, in declaration order.
 */

sp_val *standard_structure_manifest_to_val(const struct standard_structure_manifest *self);

/**
 * @brief Reads a stored manifest.
 *
 * @param raw  A dict with one entry per field.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardStructureError when raw is not a dict or lacks a field.
 */

struct standard_structure_manifest *standard_structure_manifest_from_val(const sp_val *raw);

/**
 * @brief Summarises a structure set, pinning what it was derived from.
 *
 * @param structures          The structure set.
 * @param standard_id         Standard identifier.
 * @param revision            Revision label.
 * @param corpus_fingerprint  Fingerprint of the corpus the set was derived from.
 * @param layout_fingerprint  Fingerprint of the layout it was read with.
 * @param extractor_version   Version of the corpus extractor.
 * @param created_at          Creation time; NULL for the current UTC time, to the second.
 * @return The manifest.
 */

struct standard_structure_manifest *standard_structure_store_build_manifest(
	const struct standard_structure_set *structures, const char *standard_id,
	const char *revision, const char *corpus_fingerprint, const char *layout_fingerprint,
	const char *extractor_version, const char *created_at);

/** Reads and writes one revision's derived structures, fail-closed. */

struct standard_structure_store {
	struct standard_store *store;
};

/**
 * @brief The structure store over a standard store.
 *
 * @param store  The standard store holding the revisions.
 * @return The structure store.
 */

struct standard_structure_store *standard_structure_store_new(struct standard_store *store);

/**
 * @brief The structures directory of one revision.
 *
 * @param self         The structure store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param create       Create the directory, private to its owner, when absent.
 * @return The path; NULL with a pending error on failure.
 * @exception StandardStructureError when the path is a symlink or leaves its revision.
 * @exception StandardStoreError when the revision's path is invalid.
 */

char *standard_structure_store_directory(struct standard_structure_store *self,
					 const char *standard_id, const char *revision,
					 bool create);

/**
 * @brief Writes a file of the structures directory atomically, private to its owner.
 *
 * The content goes to a temporary file in the same directory, is synced,
 * and is renamed over the target; the directory is synced after. Missing
 * parent directories are created.
 *
 * @param path     File to write.
 * @param content  Bytes to write.
 * @param len      Length of content.
 * @return 0, or -1 with a pending error.
 * @exception StandardStructureError when the target is a symlink.
 * @exception OSError when the file cannot be written.
 */

int standard_structure_store_atomic_write(const char *path, const uint8_t *content, size_t len);

/**
 * @brief Writes a structure set, but only if its manifest is true of it.
 *
 * Three things are established before anything is written: the fingerprints
 * are well formed, the manifest describes these structures, and they were
 * derived from the corpus now active.
 *
 * @param self        The structure store.
 * @param manifest    Manifest of the set.
 * @param structures  The structure set.
 * @return The directory written to; NULL with a pending error on failure.
 * @exception StandardStructureError when one of the three does not hold.
 * @exception StandardStoreError when the active corpus fails its check.
 */

char *standard_structure_store_save(struct standard_structure_store *self,
				    const struct standard_structure_manifest *manifest,
				    const struct standard_structure_set *structures);

/**
 * @brief Reads the manifest of a revision's structures.
 *
 * @param self         The structure store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardStructureError when the revision has no structures
 *            ("no structures for this revision"), or the manifest is a
 *            symlink, unreadable or malformed.
 */

struct standard_structure_manifest *standard_structure_store_load_manifest(
	struct standard_structure_store *self, const char *standard_id, const char *revision);

/**
 * @brief Loads structures, refusing any that no longer match the corpus.
 *
 * Both inputs are checked again, because either changing invalidates the
 * geometry: the corpus is what was read, the layout is how it was read.
 *
 * @param self         The structure store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param manifest     Receives the manifest; may be NULL.
 * @param structures   Receives the stored structure set, a dict with at
 *                     least "tables"; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardStructureError when there are no structures, or they
 *            are unreadable, malformed or stale.
 * @exception StandardStoreError when the active corpus fails its check.
 */

int standard_structure_store_load(struct standard_structure_store *self,
				  const char *standard_id, const char *revision,
				  struct standard_structure_manifest **manifest,
				  sp_val **structures);

/**
 * @brief Whether the structures of a revision can be used.
 *
 * A full load is the only honest test: every staleness check lives there.
 *
 * @param self         The structure store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return "READY", or "UNAVAILABLE (" the reason ")"; NULL with a pending
 *         error when the load fails in a way that is not a refusal.
 */

char *standard_structure_store_state(struct standard_structure_store *self,
				     const char *standard_id, const char *revision);

#endif
