/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Legacy remembered notes into workspace knowledge, on request only.
 *
 * Before workspace knowledge, notes were appended to a Markdown file per
 * corpus, with an optional sidecar saying who wrote each. This moves the
 * ones worth keeping into the knowledge store, with no more authority than
 * their origin earns:
 *
 *   written by the operator           ACTIVE, USER_CONFIRMED
 *   written by the model              PROPOSED, MODEL_DERIVED
 *   origin unknown (no sidecar entry) PROPOSED, IMPORTED, UNVERIFIED
 *   an instruction                    skipped: it belongs in a rule
 *   transient, too long, or empty     skipped as invalid
 *   already migrated, or known        skipped as a duplicate
 *
 * A dry run counts and changes nothing. Every migrated record keeps the
 * note's id as its source, so running it twice adds nothing. The Markdown
 * file is left as it was; a marker beside it records the migration.
 */

#ifndef STATE_KNOWLEDGE_MIGRATION_H
#define STATE_KNOWLEDGE_MIGRATION_H

#include <common/sp.h>

class KnowledgeStore;

/**
 * @brief The outcomes a migration counts notes under, in report order.
 *
 * @return "user_confirmed", "proposed_model_derived", "imported_unknown",
 *         "duplicate", "skipped_rule_like", "invalid", "superseded".
 */

const Strv *knowledge_migration_outcomes(void);

/**
 * @brief The file that records a legacy file was migrated.
 *
 * @param path  The legacy Markdown file.
 * @return `<path>.migrated.json`.
 */

char *knowledge_migration_marker(const char *path);

/**
 * @brief The notes of one legacy file, read with their sidecar when it reads.
 *
 * A sidecar that is malformed is ignored rather than fatal.
 *
 * @param path  The legacy Markdown file.
 * @return The notes (MemoryRecord *); NULL with a pending error.
 * @exception MemoryStoreError when the Markdown itself cannot be read.
 */

Vec *knowledge_migration_legacy_notes(const char *path);

/**
 * @brief Migrates a legacy file's notes into a workspace's knowledge.
 *
 * Note text is never part of the report. When applied, the marker file is
 * written beside the legacy file.
 *
 * @param store         The knowledge store.
 * @param workspace_id  Workspace the notes belong to.
 * @param path          The legacy Markdown file; a missing one reports nothing found.
 * @param apply         false counts only; true also creates the records.
 * @return A dict with "file", "found", "applied", "counts" by outcome and
 *         the "created" record ids; NULL with a pending error.
 * @exception MemoryStoreError when the legacy file cannot be read.
 * @exception KnowledgeError, SqliteError when a record cannot be stored.
 * @exception OSError when the marker cannot be written.
 */

sp_val *knowledge_migration_migrate(KnowledgeStore *store, const char *workspace_id,
				    const char *path, bool apply);

#endif
