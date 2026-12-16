/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Legacy remembered notes into workspace knowledge, on request only.
 *
 * Every migrated record keeps the note's id as its source, so running the
 * migration twice adds nothing; the Markdown file is left as it was and a
 * marker beside it records the migration.
 */

#include <client/state/knowledge_migration.h>

#include <time.h>

#include <common/sp_fs.h>
#include <client/state/memory_store.h>
#include <client/state/workspace_knowledge.h>

/**
 * @brief The outcomes a migration counts notes under, in report order.
 *
 * @return "user_confirmed", "proposed_model_derived", "imported_unknown",
 *         "duplicate", "skipped_rule_like", "invalid", "superseded".
 */

const Strv *knowledge_migration_outcomes(void)
{
	static Strv *outcomes;

	if (!outcomes)
		outcomes = Strv::of("user_confirmed", "proposed_model_derived",
				      "imported_unknown", "duplicate", "skipped_rule_like",
				      "invalid", "superseded", NULL);

	return outcomes;
}

/**
 * @brief The provenance and the outcome a note's origin earns.
 *
 * @param source      Who wrote the note.
 * @param provenance  Receives the provenance of the record.
 * @return The outcome the note is counted under.
 */

static const char *origin(enum memory_source source, enum provenance *provenance)
{
	switch (source) {
	case MEMORY_SOURCE_USER:
		*provenance = PROVENANCE_USER_CONFIRMED;

		return "user_confirmed";
	case MEMORY_SOURCE_AUTHORIZED_TOOL:
		*provenance = PROVENANCE_MODEL_DERIVED;

		return "proposed_model_derived";
	default:
		*provenance = PROVENANCE_IMPORTED;

		return "imported_unknown";
	}
}

/**
 * @brief The file that records a legacy file was migrated.
 *
 * @param path  The legacy Markdown file.
 * @return `<path>.migrated.json`.
 */

char *knowledge_migration_marker(const char *path)
{
	return sp_cat(path, ".migrated.json", NULL);
}

/**
 * @brief The notes of one legacy file, read with their sidecar when it reads.
 *
 * A sidecar that is malformed is ignored rather than fatal.
 *
 * @param path  The legacy Markdown file.
 * @return The notes (MemoryRecord *); NULL with a pending error.
 * @exception MemoryStoreError when the Markdown itself cannot be read.
 */

Vec *knowledge_migration_legacy_notes(const char *path)
{
	Vec *notes;

	notes = (MarkdownMemoryStore::create(path, MEMORY_SCOPE_PROJECT, NULL, true))->records();

	if (notes || !sp_err_is(&MemoryStoreError))
		return notes;

	sp_err_clear();

	return (MarkdownMemoryStore::create(path, MEMORY_SCOPE_PROJECT, NULL, false))->records();
}

/**
 * @brief Adds one to the count of an outcome.
 *
 * @param counts   The counts by outcome.
 * @param outcome  The outcome.
 */

static void count(sp_val *counts, const char *outcome)
{
	spv_set_int(counts, outcome, spv_get_int(counts, outcome, 0) + 1);
}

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
				    const char *path, bool apply)
{
	const Strv *outcomes = knowledge_migration_outcomes();
	sp_val *counts = spv_dict(), *created = spv_list(), *report;
	Vec *notes;
	size_t i;

	for (i = 0; i < outcomes->len; i++)
		spv_set_int(counts, outcomes->items[i], 0);

	if (sp_empty(path) || !sp_fs_is_file(path))
		return spv_dict_of("file", spv_str(path), "found", spv_int(0),
				   "applied", spv_bool(apply), "counts", counts,
				   "created", spv_list(), NULL);

	notes = knowledge_migration_legacy_notes(path);

	if (!notes)
		return NULL;

	for (i = 0; i < notes->len; i++) {
		const MemoryRecord *note = static_cast<const MemoryRecord*>(notes->items[i]);
		struct knowledge_store_add_opts opts = { 0 };
		enum provenance provenance;
		SourceRef *source;
		Record *found;
		const char *statement, *outcome;

		if (!note->active || !sp_empty(note->superseded_by)) {
			count(counts, "superseded");
			continue;
		}

		found = store->find_source(workspace_id, "legacy-note",
						    note->memory_id);

		if (found) {
			count(counts, "duplicate");
			continue;
		}

		if (sp_err())
			return NULL;

		statement = sp_join(" ", sp_split(note->content, NULL));

		if (workspace_knowledge_instruction(statement)) {
			count(counts, "skipped_rule_like");
			continue;
		}

		if (sp_empty(statement) || workspace_knowledge_transient(statement) ||
		    sp_cplen(statement) > WORKSPACE_KNOWLEDGE_STATEMENT_CHARS) {
			count(counts, "invalid");
			continue;
		}

		outcome = origin(note->source, &provenance);
		source = SourceRef::create("legacy-note", note->memory_id,
					workspace_knowledge_digest((const uint8_t *)note->content,
								   strlen(note->content)),
					NULL, "");

		found = store->duplicate(workspace_id, KIND_PROJECT_FACT,
						  sp_cpslice(statement, 0, 60), statement, NULL);

		if (found) {
			count(counts, "duplicate");
			continue;
		}

		if (sp_err())
			return NULL;

		count(counts, outcome);

		if (apply) {
			Record *record;

			opts.sources = Vec::create();
			((Vec *)opts.sources)->push(source);
			record = store->add(workspace_id, KIND_PROJECT_FACT,
						     sp_cpslice(statement, 0, 60), statement,
						     provenance, &opts);

			if (!record)
				return NULL;

			spv_append(created, spv_str(record->record_id));
		}
	}

	report = spv_dict_of("file", spv_str(path), "found", spv_int((int64_t)notes->len),
			     "applied", spv_bool(apply), "counts", counts, "created", created,
			     NULL);

	if (apply) {
		time_t now = time(NULL);
		struct tm tm;
		char stamp[32];
		char *text;

		gmtime_r(&now, &tm);
		strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &tm);
		text = sp_json_dumps_ex(spv_dict_of("workspace", spv_str(workspace_id),
						    "migrated_at", spv_str(stamp),
						    "counts", counts, "created", created, NULL),
					0, 1);

		if (!text || sp_fs_write_text(knowledge_migration_marker(path), text) < 0)
			return NULL;
	}

	return report;
}
