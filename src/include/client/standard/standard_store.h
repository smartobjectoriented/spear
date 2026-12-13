/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Private filesystem store for authoritative standard corpora and the
 * indexes derived from them.
 *
 * One directory per standard and revision holds the canonical corpus (one
 * JSON file per source unit), its manifest, and the lexical, vector and
 * cross-reference indexes built over it. Every write is atomic, every path is
 * confined to the store, and the canonical corpus never depends on an index.
 */

#ifndef STANDARD_STANDARD_STORE_H
#define STANDARD_STANDARD_STORE_H

#include <pthread.h>

#include <common/sp.h>
#include <client/standard/standard_progress.h>
#include <client/standard/standard_schema.h>

struct standard_binding;
struct standard_cross_reference_index_manifest;
struct standard_document_unit;
struct standard_index_manifest;
struct standard_ingestion_manifest;
struct standard_vector_index_manifest;

/** Every index was built on the active corpus. */

#define STANDARD_STORE_INDEX_STATE_READY "READY"

/** An index is missing or was built on another corpus. */

#define STANDARD_STORE_INDEX_STATE_REBUILD_REQUIRED "REBUILD_REQUIRED"

/**
 * The vector index's matrix, beside its index.json: float32, one row per
 * source id in index["ids"] order. Mapped, never parsed.
 */

#define STANDARD_STORE_VECTORS_FILE "vectors.npy"

/** Value of a vector manifest's vector_index_format for that layout. */

#define STANDARD_STORE_VECTOR_FORMAT "float32-npy-v1"

/**
 * Per revision: what was last verified in full, and the on-disk stamp of the
 * files it was verified from.
 */

#define STANDARD_STORE_VERIFICATION_FILE "verified.json"

/** Per revision: how the document is searched. */

#define STANDARD_STORE_RETRIEVAL_SETTINGS_FILE "retrieval.json"

SP_EXC_DECLARE(StandardStoreError);
SP_EXC_DECLARE(StandardCollisionError);

/**
 * @brief The retrieval modes a document can be searched in.
 *
 * @return "lexical", "vector", "hybrid", in that order.
 */

const struct sp_strv *standard_store_retrieval_modes(void);

/**
 * @brief Names a candidate corpus by what it contains.
 *
 * Re-extracting the same corpus gives the same name, so storing it again is
 * idempotent.
 *
 * @param corpus_manifest_sha256  Fingerprint of the candidate's units.
 * @return "cand-" followed by the first 16 characters of the fingerprint.
 */

char *standard_store_candidate_id_for(const char *corpus_manifest_sha256);

/**
 * @brief Names the archived generation of a corpus that was replaced.
 *
 * @param corpus_manifest_sha256  Fingerprint of the archived corpus.
 * @return "gen-" followed by the first 16 characters of the fingerprint.
 */

char *standard_store_generation_id_for(const char *corpus_manifest_sha256);

/**
 * @brief Fingerprint of a canonical corpus.
 *
 * The units are ordered by source id first, so the result depends on what
 * they are and not on the order they were extracted in.
 *
 * @param units  Elements: struct standard_document_unit *.
 * @return The lowercase SHA-256 of the canonical JSON of the ordered units.
 */

char *standard_store_corpus_fingerprint(const struct sp_vec *units);

/** One ingested document: an entry of standard_store_list_standards(). */

struct standard_store_revision {
	const char *standard_id;
	const char *revision;
};

/**
 * @brief A confined, atomic store.
 *
 * memo and tree_stamps are the store's own bookkeeping: what this process
 * has already read, keyed by what it was read from, and the recent stamp of
 * each corpus directory. Only root is meant to be read from outside.
 */

struct standard_store {
	const char *root;		/**< resolved directory the store lives in */
	struct sp_map *memo;		/**< artefact key -> stamp and value read under it */
	struct sp_map *tree_stamps;	/**< directory -> its last computed stamp */
	pthread_mutex_t lock;		/**< guards memo and tree_stamps */
};

/**
 * @brief Opens the store rooted at a directory, creating it when absent.
 *
 * The directory is made private to its owner when this process owns it; a
 * store owned by another user is used as it is.
 *
 * @param root  Directory of the store; a leading "~" is expanded.
 * @return The store; NULL with a pending error on failure.
 * @exception StandardStoreError when root is a symlink.
 * @exception OSError when the directory cannot be created or read.
 */

struct standard_store *standard_store_new(const char *root);

/**
 * @brief Directory of one revision of one standard.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier, a single safe path component.
 * @param revision     Revision label, a single safe path component.
 * @param create       Create the directory, private to its owner, when absent.
 * @return The path; NULL with a pending error on failure.
 * @exception StandardStoreError when an identifier is not a safe component,
 *            or the path crosses a symlink or leaves the store.
 * @exception OSError when the directory cannot be created.
 */

char *standard_store_revision_dir(struct standard_store *self, const char *standard_id,
				  const char *revision, bool create);

/**
 * @brief Stores a freshly ingested corpus as the active one of its revision.
 *
 * The manifest is written last: it is what makes the directory a corpus. A
 * revision that already holds the same PDF and the same corpus is verified
 * and left alone; one that holds anything else is never overwritten.
 *
 * @param self          The store.
 * @param manifest      Manifest of the ingestion.
 * @param units         Elements: struct standard_document_unit *.
 * @param source_pdf    The source PDF to retain beside the corpus; NULL to keep none.
 * @param progress      Called as the units are written; may be NULL.
 * @param progress_ctx  Passed to progress.
 * @return The manifest now stored (the existing one when the revision was
 *         already there); NULL with a pending error on failure.
 * @exception StandardStoreError when the manifest does not describe the
 *            units, or a unit belongs to another standard or revision.
 * @exception StandardCollisionError when the revision exists with another
 *            PDF or another corpus.
 * @exception OSError when a file cannot be written.
 */

struct standard_ingestion_manifest *standard_store_save_ingestion(
	struct standard_store *self, struct standard_ingestion_manifest *manifest,
	const struct sp_vec *units, const struct sp_bytes *source_pdf,
	standard_progress_fn progress, void *progress_ctx);

/**
 * @brief Changes a stored corpus's classification.
 *
 * Only the classification moves. It is part of no fingerprint and of no
 * binding, so nothing else has to be rebuilt.
 *
 * @param self           The store.
 * @param standard_id    Standard identifier.
 * @param revision       Revision label.
 * @param source_origin  The new classification.
 * @return The previous classification; NULL with a pending error on failure.
 * @exception StandardStoreError when the revision's path or manifest is invalid.
 * @exception FileNotFoundError when the revision has no manifest.
 */

const char *standard_store_reclassify_origin(struct standard_store *self,
					      const char *standard_id, const char *revision,
					      const char *source_origin);

/**
 * @brief Reads the manifest of the active corpus.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardStoreError when the path is invalid or the file is not a JSON object.
 * @exception FileNotFoundError when the revision has no manifest.
 * @exception StandardSchemaError when the manifest is malformed.
 */

struct standard_ingestion_manifest *standard_store_load_manifest(struct standard_store *self,
								 const char *standard_id,
								 const char *revision);

/**
 * @brief The canonical units, ordered by source id.
 *
 * Read once per process while the corpus is unchanged on disk; the vector
 * returned is shared and must not be modified.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return Elements: struct standard_document_unit *; NULL with a pending error on failure.
 * @exception StandardStoreError when the corpus is unavailable or holds a malformed entry.
 */

struct sp_vec *standard_store_load_units(struct standard_store *self, const char *standard_id,
					 const char *revision);

/**
 * @brief Reads one canonical unit by its source id.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param source_id    Identifier of the unit, "std-" and 32 hex digits.
 * @return The unit; NULL with a pending error on failure.
 * @exception StandardStoreError when the id is malformed, the path is a
 *            symlink, or the unit read does not carry that identity.
 * @exception KeyError when the corpus holds no such unit.
 */

struct standard_document_unit *standard_store_resolve_source(struct standard_store *self,
							       const char *standard_id,
							       const char *revision,
							       const char *source_id);

/**
 * @brief Checks the canonical corpus against its manifest.
 *
 * A full check rehashes every unit and the retained PDF. It is skipped while
 * the files it last read are unchanged on disk, unless force is set.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param force        Check in full whatever was recorded.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardStoreError when the corpus does not match its manifest.
 * @exception FileNotFoundError when the revision has no manifest.
 */

struct standard_ingestion_manifest *standard_store_verify_corpus(struct standard_store *self,
								 const char *standard_id,
								 const char *revision,
								 bool force);

/**
 * @brief Stores the lexical index of a revision.
 *
 * @param self      The store.
 * @param manifest  Manifest of the index.
 * @param index     The index, a dict.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the index was built on another corpus
 *            or its path is a symlink.
 */

int standard_store_save_index(struct standard_store *self,
			      const struct standard_index_manifest *manifest,
			      const sp_val *index);

/**
 * @brief Loads the lexical index of a revision, checked against the corpus.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param force        Check in full whatever was recorded.
 * @param manifest     Receives the manifest; may be NULL.
 * @param index        Receives the index, a dict shared with later loads; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the index is stale or fails a fingerprint.
 * @exception FileNotFoundError when the revision has no lexical index.
 */

int standard_store_load_index(struct standard_store *self, const char *standard_id,
			      const char *revision, bool force,
			      struct standard_index_manifest **manifest, sp_val **index);

/**
 * @brief Stores the vector index of a revision.
 *
 * The matrix is written first and the manifest last: the manifest is what
 * makes the directory an index.
 *
 * @param self         The store.
 * @param manifest     Manifest of the index.
 * @param index        The index, a dict whose "vectors" entry names the matrix file.
 * @param vectors      The matrix file's bytes, whose SHA-256 index["vectors"] names.
 * @param vectors_len  Length of vectors.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the index was built on another corpus,
 *            its path is a symlink, or the bytes do not match the index.
 */

int standard_store_save_vector_index(struct standard_store *self,
				     const struct standard_vector_index_manifest *manifest,
				     const sp_val *index, const uint8_t *vectors,
				     size_t vectors_len);

/**
 * @brief Loads the vector index of a revision, checked against the corpus.
 *
 * index["matrix"] holds the vectors as a pointer value tagged
 * "vector_matrix": a struct vector_matrix * (standard/vector_matrix.h),
 * mapped from the matrix file and shared by every search of the process. Row
 * i of the matrix is the vector of index["ids"][i].
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param force        Check in full whatever was recorded.
 * @param manifest     Receives the manifest; may be NULL.
 * @param index        Receives the index, a dict shared with later loads; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the index is in a retired format, is
 *            stale, is malformed, or fails a fingerprint or checksum.
 * @exception FileNotFoundError when the revision has no vector index.
 */

int standard_store_load_vector_index(struct standard_store *self, const char *standard_id,
				     const char *revision, bool force,
				     struct standard_vector_index_manifest **manifest,
				     sp_val **index);

/**
 * @brief Stores the cross-reference index of a revision.
 *
 * @param self      The store.
 * @param manifest  Manifest of the index.
 * @param index     The index, a dict.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the index was built on another corpus
 *            or its path is a symlink.
 */

int standard_store_save_cross_reference_index(
	struct standard_store *self,
	const struct standard_cross_reference_index_manifest *manifest, const sp_val *index);

/**
 * @brief Loads the cross-reference index of a revision, checked against the corpus.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param force        Check in full whatever was recorded.
 * @param manifest     Receives the manifest; may be NULL.
 * @param index        Receives the index, a dict shared with later loads; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the index is stale, malformed, or names
 *            a source the corpus does not hold.
 * @exception FileNotFoundError when the revision has no cross-reference index.
 */

int standard_store_load_cross_reference_index(
	struct standard_store *self, const char *standard_id, const char *revision, bool force,
	struct standard_cross_reference_index_manifest **manifest, sp_val **index);

/**
 * @brief The identity a session binds to: the corpus and every index over it.
 *
 * The lexical index is required. The vector and cross-reference indexes are
 * optional and leave their fingerprint empty when absent or unusable.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param bound_at     Time the session bound, recorded as given; may be NULL.
 * @return The binding; NULL with a pending error on failure.
 * @exception StandardStoreError when the corpus or the lexical index fails its check.
 * @exception FileNotFoundError when the corpus or the lexical index is absent.
 */

struct standard_binding *standard_store_binding(struct standard_store *self,
						const char *standard_id, const char *revision,
						const char *bound_at);

/**
 * @brief Checks the corpus and every index in full, whatever was recorded.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return A dict with the keys "corpus", "lexical", "vector" and "crossrefs",
 *         each "ok", "absent" or "FAILED: " and the reason; NULL with a
 *         pending error when a check fails in another way.
 */

sp_val *standard_store_verify_everything(struct standard_store *self, const char *standard_id,
					 const char *revision);

/**
 * @brief Stores a re-extraction beside the active corpus without activating it.
 *
 * @param self         The store.
 * @param manifest     Manifest of the candidate.
 * @param units        Elements: struct standard_document_unit *.
 * @param diagnostics  What the re-extraction measured, a dict.
 * @param layout       The layout artifact's bytes; NULL when there is none.
 * @return The candidate's id; NULL with a pending error on failure.
 * @exception StandardStoreError when the manifest does not describe the
 *            units, or a unit belongs to another standard or revision.
 * @exception StandardCollisionError when the candidate comes from another PDF.
 * @exception FileNotFoundError when the revision has no active corpus.
 */

char *standard_store_save_candidate(struct standard_store *self,
				    const struct standard_ingestion_manifest *manifest,
				    const struct sp_vec *units, const sp_val *diagnostics,
				    const struct sp_bytes *layout);

/**
 * @brief The candidates stored for a revision.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The candidate ids, sorted; NULL with a pending error on failure.
 * @exception StandardStoreError when the revision's path is invalid.
 */

struct sp_strv *standard_store_list_candidates(struct standard_store *self,
					       const char *standard_id, const char *revision);

/**
 * @brief Loads a candidate corpus and checks it against its own manifest.
 *
 * @param self          The store.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Candidate id, "cand-" and 16 hex digits.
 * @param manifest      Receives the candidate's manifest; may be NULL.
 * @param units         Receives its units (struct standard_document_unit *),
 *                      ordered by source id; may be NULL.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the id is malformed or unknown, or the
 *            candidate fails its integrity check.
 */

int standard_store_load_candidate(struct standard_store *self, const char *standard_id,
				  const char *revision, const char *candidate_id,
				  struct standard_ingestion_manifest **manifest,
				  struct sp_vec **units);

/**
 * @brief What a candidate's re-extraction measured.
 *
 * @param self          The store.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Candidate id.
 * @return The diagnostics, a dict; NULL with a pending error on failure.
 * @exception StandardStoreError when the id is malformed or the file is not a JSON object.
 * @exception FileNotFoundError when the candidate has no diagnostics.
 */

sp_val *standard_store_load_candidate_diagnostics(struct standard_store *self,
						  const char *standard_id,
						  const char *revision,
						  const char *candidate_id);

/**
 * @brief The archived generations of a revision.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The generation ids, sorted; NULL with a pending error on failure.
 * @exception StandardStoreError when the revision's path is invalid.
 */

struct sp_strv *standard_store_list_generations(struct standard_store *self,
						const char *standard_id, const char *revision);

/**
 * @brief Whether the indexes were built on the active corpus.
 *
 * Derived from what each index manifest claims to be built on: a stored flag
 * would go stale the moment an index was rebuilt.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return STANDARD_STORE_INDEX_STATE_READY or
 *         STANDARD_STORE_INDEX_STATE_REBUILD_REQUIRED; NULL with a pending
 *         error on failure.
 * @exception StandardStoreError when an index manifest is a symlink or not a JSON object.
 */

const char *standard_store_index_state(struct standard_store *self, const char *standard_id,
				       const char *revision);

/**
 * @brief Replaces the active corpus with a candidate.
 *
 * The previous corpus is archived as a generation first, so it stays
 * recoverable. Every derived index is removed; the promoted corpus keeps the
 * active one's classification.
 *
 * @param self          The store.
 * @param standard_id   Standard identifier.
 * @param revision      Revision label.
 * @param candidate_id  Candidate to promote.
 * @return The manifest of the corpus now active; NULL with a pending error on failure.
 * @exception StandardStoreError when the candidate belongs to another
 *            binding, is identical to the active corpus, or its generation
 *            directory is already populated.
 * @exception StandardCollisionError when the candidate comes from another PDF.
 * @exception OSError when a directory cannot be moved.
 */

struct standard_ingestion_manifest *standard_store_promote_candidate(
	struct standard_store *self, const char *standard_id, const char *revision,
	const char *candidate_id);

/**
 * @brief Records an operator's verdict on the corpus, leaving its identity alone.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param status       The verdict.
 * @param reviewer     Who reviewed.
 * @param reviewed_at  When, as an ISO 8601 time.
 * @param evidence     What the verdict rests on, a dict.
 * @return The updated manifest; NULL with a pending error on failure.
 * @exception StandardStoreError when the corpus fails its check.
 */

struct standard_ingestion_manifest *standard_store_record_human_validation(
	struct standard_store *self, const char *standard_id, const char *revision,
	enum human_validation_status status, const char *reviewer, const char *reviewed_at,
	const sp_val *evidence);

/**
 * @brief Every ingested standard and revision, skipping anything malformed.
 *
 * @param self  The store.
 * @return Elements: struct standard_store_revision *, sorted by standard then
 *         revision; NULL with a pending error on failure.
 * @exception OSError when the store's directory cannot be read.
 */

struct sp_vec *standard_store_list_standards(struct standard_store *self);

/**
 * @brief Records how a document is searched, with the document.
 *
 * Kept out of every fingerprint on purpose: the indexes are the same
 * whichever way they are searched.
 *
 * @param self                 The store.
 * @param standard_id          Standard identifier.
 * @param revision             Revision label.
 * @param mode                 One of standard_store_retrieval_modes().
 * @param evidence_completion  How many units complete a piece of evidence, 0 or more.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when mode or evidence_completion is invalid.
 * @exception FileNotFoundError when the revision has no manifest.
 */

int standard_store_save_retrieval_settings(struct standard_store *self, const char *standard_id,
					   const char *revision, const char *mode,
					   int64_t evidence_completion);

/**
 * @brief What standard_store_save_retrieval_settings() recorded.
 *
 * A malformed file is an error, not an empty answer: silently searching a
 * validated document some other way is what the file exists to stop.
 *
 * @param self         The store.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return A dict with "mode" and "evidence_completion", empty when nothing
 *         was recorded; NULL with a pending error on failure.
 * @exception StandardStoreError when the file is malformed.
 */

sp_val *standard_store_load_retrieval_settings(struct standard_store *self,
					       const char *standard_id, const char *revision);

/**
 * @brief Reads a JSON object from a file of the store.
 *
 * @param path  File to read.
 * @return The object, a dict; NULL with a pending error on failure.
 * @exception StandardStoreError when the file is a symlink or does not hold a JSON object.
 * @exception FileNotFoundError when the file does not exist.
 * @exception JSONDecodeError when the file is not JSON.
 */

sp_val *standard_store_read_json(const char *path);

/**
 * @brief Writes a file of the store atomically, private to its owner.
 *
 * The content goes to a temporary file in the same directory, is synced,
 * and is renamed over the target; the directory is synced after. Missing
 * parent directories are created.
 *
 * @param path     File to write.
 * @param content  Bytes to write.
 * @param len      Length of content.
 * @return 0, or -1 with a pending error.
 * @exception StandardStoreError when the target is a symlink.
 * @exception OSError when the file cannot be written.
 */

int standard_store_atomic_write(const char *path, const uint8_t *content, size_t len);

#endif
