/* SPDX-License-Identifier: Apache-2.0 */
/* Conservative one-hop resolution of explicit standard section references. */

#ifndef STANDARD_STANDARD_CROSSREFS_H
#define STANDARD_STANDARD_CROSSREFS_H

#include <common/sp.h>
#include <client/standard/standard_progress.h>

struct standard_cross_reference_index_manifest;
struct standard_document_unit;
struct standard_store;

#define STANDARD_CROSSREFS_RESOLVER_VERSION "standard-crossrefs-v1"

/**
 * @brief Tells whether a unit is the one that opens its clause.
 *
 * A reference to a clause resolves only when exactly one unit anchors it. A
 * unit of schema 2 or later anchors its clause when the extractor classified
 * it as a heading; an older one when its text starts with the clause number.
 *
 * @param unit  Unit to test.
 * @return true when the unit anchors its section; false when it has none.
 */

bool standard_crossrefs_section_anchor(const struct standard_document_unit *unit);

/** Options of standard_crossrefs_rebuild_cross_reference_index(). */

struct standard_crossrefs_rebuild_cross_reference_index_opts {
	const char *resolver_version;	/**< NULL means STANDARD_CROSSREFS_RESOLVER_VERSION */
	const char *created_at;		/**< NULL or "" means now, UTC, to the second */
	standard_progress_fn progress;	/**< NULL reports nothing */
	void *progress_ctx;
};

/**
 * @brief Resolves every explicit section reference of a corpus and stores the index.
 *
 * Each reference is resolved, ambiguous or unresolved; only a section with
 * exactly one anchoring unit resolves, and to that unit alone.
 *
 * @param store        Store holding the corpus; receives the index.
 * @param standard_id  Standard to index.
 * @param revision     Revision of that standard.
 * @param opts         Options; NULL means the defaults.
 * @return The manifest of the stored index; NULL with a pending error on
 *         failure.
 * @exception StandardStoreError when the corpus does not verify or the index
 *            cannot be stored.
 * @exception StandardSchemaError when the manifest cannot be built.
 */

struct standard_cross_reference_index_manifest *
standard_crossrefs_rebuild_cross_reference_index(
	struct standard_store *store, const char *standard_id, const char *revision,
	const struct standard_crossrefs_rebuild_cross_reference_index_opts *opts);

#endif
