/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Structured access to SPEAR's human-readable Markdown memories.
 *
 * Markdown remains the source of truth. An optional JSON sidecar stores the
 * metadata Markdown cannot represent without making the file unpleasant to
 * edit by hand. Deleting the sidecar loses only enrichment (tags,
 * supersession and validation metadata), never the memories themselves.
 */

#ifndef STATE_MEMORY_STORE_H
#define STATE_MEMORY_STORE_H

#include <time.h>

#include <common/sp.h>

/** @brief Version of the sidecar format this module reads and writes. */

#define MEMORY_STORE_SCHEMA_VERSION 1

/**
 * @brief A memory or its metadata is malformed (a ValueError).
 */

SP_EXC_DECLARE(MemoryStoreError);

/**
 * @brief What a memory is about.
 */

enum memory_scope {
	MEMORY_SCOPE_USER,
	MEMORY_SCOPE_PROJECT,
	MEMORY_SCOPE_CORPUS,
	MEMORY_SCOPE_PROCEDURE,
};

/**
 * @brief The string value of a scope, e.g. "task_derived_procedure".
 *
 * @param scope  The scope.
 * @return The value kept in the sidecar; NULL for a value out of range.
 */

const char *memory_scope_str(enum memory_scope scope);

/**
 * @brief Finds the scope that has this string value.
 *
 * @param value  A value such as "project".
 * @param out    Receives the scope.
 * @return false when no scope has this value; *out is then untouched.
 */

bool memory_scope_parse(const char *value, enum memory_scope *out);

/**
 * @brief Who wrote a memory.
 */

enum memory_source {
	MEMORY_SOURCE_IMPORTED,
	MEMORY_SOURCE_USER,
	MEMORY_SOURCE_AUTHORIZED_TOOL,
};

/**
 * @brief The string value of a source, e.g. "markdown_import".
 *
 * @param source  The source.
 * @return The value kept in the sidecar; NULL for a value out of range.
 */

const char *memory_source_str(enum memory_source source);

/**
 * @brief Finds the source that has this string value.
 *
 * @param value  A value such as "authorized_tool".
 * @param out    Receives the source.
 * @return false when no source has this value; *out is then untouched.
 */

bool memory_source_parse(const char *value, enum memory_source *out);

/**
 * @brief One memory: a Markdown line and what the sidecar adds to it.
 */

struct memory_record {
	const char *memory_id;       /**< "mem_" and 24 hexadecimal digits. */
	const char *content;
	enum memory_scope scope;
	enum memory_source source;
	const char *provenance;
	const char *created_at;
	const char *updated_at;
	double confidence;           /**< Between zero and one. */
	struct sp_strv *tags;
	struct sp_strv *supersedes;  /**< Ids of the memories this one replaces. */
	const char *superseded_by;   /**< Id of the memory that replaced it, or NULL. */
	const char *last_validated;  /**< Timestamp, or NULL. */
	bool active;
};

/**
 * @brief Creates a validated record.
 *
 * @param memory_id       Identifier; must start with "mem_".
 * @param content         The memory; must not be blank.
 * @param scope           What it is about.
 * @param source          Who wrote it.
 * @param provenance      Where it came from.
 * @param created_at      Creation timestamp.
 * @param updated_at      Last change timestamp.
 * @param confidence      Between zero and one; 1.0 by default.
 * @param tags            Tags, or NULL for none.
 * @param supersedes      Replaced ids, or NULL for none.
 * @param superseded_by   Replacing id, or NULL.
 * @param last_validated  Timestamp, or NULL.
 * @param active          true by default.
 * @return The record; NULL with a pending error.
 * @exception MemoryStoreError for a malformed id, a blank content or a
 *            confidence outside [0, 1].
 */

struct memory_record *memory_record_new(const char *memory_id, const char *content,
					enum memory_scope scope, enum memory_source source,
					const char *provenance, const char *created_at,
					const char *updated_at, double confidence,
					const struct sp_strv *tags,
					const struct sp_strv *supersedes,
					const char *superseded_by, const char *last_validated,
					bool active);

/**
 * @brief The record as a dict, enums as their string values.
 *
 * @param self  The record.
 * @return The dict.
 */

sp_val *memory_record_to_val(const struct memory_record *self);

/**
 * @brief Reads a record back from its dict.
 *
 * @param raw  A dict as memory_record_to_val() makes it; confidence, tags,
 *             supersedes, superseded_by, last_validated and active may be
 *             missing.
 * @return The record; NULL with a pending error.
 * @exception MemoryStoreError when a key is missing or a value is mistyped.
 */

struct memory_record *memory_record_from_val(const sp_val *raw);

/**
 * @brief The memories chosen for one query.
 */

struct memory_selection {
	struct sp_vec *records; /**< struct memory_record *, most relevant first. */
	const char *query;
	int64_t total_active;
	int64_t excluded_count;
};

/**
 * @brief Creates a selection.
 *
 * @param records         The chosen records (struct memory_record *).
 * @param query           The query they were chosen for.
 * @param total_active    Active memories that were eligible.
 * @param excluded_count  Eligible memories left out.
 * @return The selection.
 */

struct memory_selection *memory_selection_new(struct sp_vec *records, const char *query,
					      int64_t total_active, int64_t excluded_count);

/**
 * @brief The selection as the prompt section a turn is given.
 *
 * @param self  The selection.
 * @return The section, preceded by a blank line; "" when nothing was selected.
 */

char *memory_selection_render(const struct memory_selection *self);

/**
 * @brief Markdown-authoritative memory store with optional metadata enrichment.
 */

struct markdown_memory_store {
	const char *path;          /**< The Markdown file. */
	const char *metadata_path; /**< The JSON sidecar. */
	enum memory_scope default_scope;
	bool read_metadata;        /**< false ignores the sidecar when reading. */
};

/**
 * @brief Creates a store over a Markdown file; nothing is read or created yet.
 *
 * @param markdown_path  The Markdown file.
 * @param default_scope  Scope of the memories the sidecar says nothing about;
 *                       MEMORY_SCOPE_PROJECT by default.
 * @param metadata_path  The sidecar; NULL for `<markdown_path>.metadata.json`.
 * @param read_metadata  true by default; false reads the Markdown alone.
 * @return The store.
 */

struct markdown_memory_store *markdown_memory_store_new(const char *markdown_path,
							enum memory_scope default_scope,
							const char *metadata_path,
							bool read_metadata);

/**
 * @brief Every memory in the Markdown file, enriched by the sidecar where present.
 *
 * The Markdown decides what exists; the sidecar only adds what Markdown
 * cannot express. A memory with no sidecar entry is complete, just plain.
 *
 * @param self  The store.
 * @return The records (struct memory_record *) in file order, empty when the
 *         file does not exist; NULL with a pending error.
 * @exception MemoryStoreError when the Markdown cannot be read or the
 *            sidecar is malformed or of another schema.
 */

struct sp_vec *markdown_memory_store_records(struct markdown_memory_store *self);

/**
 * @brief The optional arguments of markdown_memory_store_add().
 *
 * A zeroed structure gives the defaults.
 */

struct markdown_memory_store_add_opts {
	const enum memory_scope *scope;   /**< NULL for the store's default scope. */
	const enum memory_source *source; /**< NULL for MEMORY_SOURCE_USER. */
	const char *provenance;           /**< NULL for "explicit". */
	sp_val *confidence;               /**< A float; NULL for 1.0. */
	const struct sp_strv *tags;       /**< NULL for none. */
	const struct sp_strv *supersedes; /**< Ids this memory replaces; NULL for none. */
	const struct timespec *now;       /**< The instant to record; NULL for the clock. */
};

/**
 * @brief Appends one memory to the Markdown and records its metadata beside it.
 *
 * Superseded memories stay in the Markdown but are marked inactive in the
 * sidecar. A failed sidecar write loses enrichment, never the memory itself.
 *
 * @param self     The store.
 * @param content  The memory: one non-empty line once stripped.
 * @param opts     The optional arguments; NULL for the defaults.
 * @return The new record; NULL with a pending error.
 * @exception MemoryStoreError for an empty or multi-line content, an unknown
 *            superseded id, or an unreadable store.
 * @exception OSError when the Markdown or the sidecar cannot be written.
 */

struct memory_record *markdown_memory_store_add(struct markdown_memory_store *self,
						const char *content,
						const struct markdown_memory_store_add_opts *opts);

/**
 * @brief The memories worth injecting for a query, most relevant first.
 *
 * With a query only matching memories are offered; without one everything
 * active is eligible and file order decides.
 *
 * @param self      The store.
 * @param query     The request text; NULL or "" for no query.
 * @param scopes    Scopes allowed; NULL allows every scope.
 * @param n_scopes  Number of scopes; with a non-NULL scopes, 0 allows none.
 * @param limit     Most records to return; 12 by default, at least 1.
 * @return The selection; NULL with a pending error.
 * @exception MemoryStoreError when limit is below 1 or the store is unreadable.
 */

struct memory_selection *markdown_memory_store_select(struct markdown_memory_store *self,
						      const char *query,
						      const enum memory_scope *scopes,
						      size_t n_scopes, int64_t limit);

/**
 * @brief Number of memories in the Markdown file.
 *
 * @param self  The store.
 * @return The count; -1 with a pending error.
 * @exception MemoryStoreError as markdown_memory_store_records().
 */

int64_t markdown_memory_store_count(struct markdown_memory_store *self);

#endif
