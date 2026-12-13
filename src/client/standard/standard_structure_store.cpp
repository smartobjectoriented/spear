/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Private store for derived table geometry, kept beside the canonical corpus.
 *
 * Structures are derived, never authoritative. The store pins the corpus and
 * layout fingerprints they were built from, so a structure set that no longer
 * matches the corpus fails closed instead of being read as current.
 */

#include <fcntl.h>
#include <time.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>
#include <client/standard/standard_structure.h>
#include <client/standard/standard_structure_store.h>

static const char *const SHA256 = "^[0-9a-f]{64}$";

/**
 * @brief The current UTC time to the second, as "YYYY-MM-DDTHH:MM:SS+00:00".
 *
 * @return The timestamp.
 */

static char *utc_now(void)
{
	char text[64];
	time_t now = time(NULL);
	struct tm tm;

	gmtime_r(&now, &tm);
	strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%S+00:00", &tm);

	return sp_strdup(text);
}

/**
 * @brief The message of the TypeError raised when a non-mapping is indexed by a string.
 *
 * @param raw  The value that was indexed.
 * @return The message, as the original lookup reports it.
 */

static char *subscript_error(const sp_val *raw)
{
	switch (spv_kind(raw)) {
	case SPV_LIST:
		return sp_strdup("list indices must be integers or slices, not str");
	case SPV_STR:
		return sp_strdup("string indices must be integers, not 'str'");
	case SPV_BOOL:
		return sp_strdup("'bool' object is not subscriptable");
	case SPV_INT:
		return sp_strdup("'int' object is not subscriptable");
	case SPV_FLOAT:
		return sp_strdup("'float' object is not subscriptable");
	default:
		return sp_strdup("'NoneType' object is not subscriptable");
	}
}

/**
 * @brief Optional text of a field: NULL for a null value, the text form otherwise.
 *
 * @param value  The stored value.
 * @return The text, or NULL.
 */

static const char *text_of(const sp_val *value)
{
	return spv_is_none(value) ? NULL : spv_to_str(value);
}

/**
 * @brief A string field of the manifest as a value: None when the field is NULL.
 *
 * @param text  The field.
 * @return The value.
 */

static sp_val *str_val(const char *text)
{
	return text ? spv_str(text) : NULL;
}

/**
 * @brief An empty manifest.
 *
 * @return A manifest with every field zero or NULL.
 */

struct standard_structure_manifest *standard_structure_manifest_new(void)
{
	return SP_NEW(struct standard_structure_manifest);
}

/**
 * @brief The manifest as it is stored.
 *
 * @param self  The manifest.
 * @return A dict with one entry per field, in declaration order.
 */

sp_val *standard_structure_manifest_to_val(const struct standard_structure_manifest *self)
{
	return spv_dict_of(
		"schema_version", spv_int(self->schema_version),
		"standard_id", str_val(self->standard_id),
		"revision", str_val(self->revision),
		"corpus_fingerprint", str_val(self->corpus_fingerprint),
		"layout_fingerprint", str_val(self->layout_fingerprint),
		"extractor_version", str_val(self->extractor_version),
		"structure_extractor_version", str_val(self->structure_extractor_version),
		"table_count", spv_int(self->table_count),
		"bitfield_count", spv_int(self->bitfield_count),
		"continuation_count", spv_int(self->continuation_count),
		"warning_count", spv_int(self->warning_count),
		"auto_geometry_ok", spv_int(self->auto_geometry_ok),
		"needs_review", spv_int(self->needs_review),
		"rejected_geometry", spv_int(self->rejected_geometry),
		"structure_fingerprint", str_val(self->structure_fingerprint),
		"created_at", str_val(self->created_at),
		NULL);
}

/**
 * @brief Reads a stored manifest.
 *
 * @param raw  A dict with one entry per field.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardStructureError when raw is not a dict or lacks a field.
 */

struct standard_structure_manifest *standard_structure_manifest_from_val(const sp_val *raw)
{
	static const char *const fields[] = {
		"schema_version", "standard_id", "revision", "corpus_fingerprint",
		"layout_fingerprint", "extractor_version", "structure_extractor_version",
		"table_count", "bitfield_count", "continuation_count", "warning_count",
		"auto_geometry_ok", "needs_review", "rejected_geometry",
		"structure_fingerprint", "created_at",
	};
	struct standard_structure_manifest *self;
	size_t i;

	if (!spv_is_dict(raw))
		return static_cast<struct standard_structure_manifest*>(sp_raise(&StandardStructureError, "malformed structure manifest: %s",
				subscript_error(raw)));

	for (i = 0; i < SP_ARRAY_LEN(fields); i++) {
		if (!spv_has(raw, fields[i]))
			return static_cast<struct standard_structure_manifest*>(sp_raise(&StandardStructureError,
					"malformed structure manifest: '%s'", fields[i]));
	}

	self = standard_structure_manifest_new();
	self->schema_version = spv_as_int(spv_get(raw, "schema_version"), 0);
	self->standard_id = text_of(spv_get(raw, "standard_id"));
	self->revision = text_of(spv_get(raw, "revision"));
	self->corpus_fingerprint = text_of(spv_get(raw, "corpus_fingerprint"));
	self->layout_fingerprint = text_of(spv_get(raw, "layout_fingerprint"));
	self->extractor_version = text_of(spv_get(raw, "extractor_version"));
	self->structure_extractor_version =
		text_of(spv_get(raw, "structure_extractor_version"));
	self->table_count = spv_as_int(spv_get(raw, "table_count"), 0);
	self->bitfield_count = spv_as_int(spv_get(raw, "bitfield_count"), 0);
	self->continuation_count = spv_as_int(spv_get(raw, "continuation_count"), 0);
	self->warning_count = spv_as_int(spv_get(raw, "warning_count"), 0);
	self->auto_geometry_ok = spv_as_int(spv_get(raw, "auto_geometry_ok"), 0);
	self->needs_review = spv_as_int(spv_get(raw, "needs_review"), 0);
	self->rejected_geometry = spv_as_int(spv_get(raw, "rejected_geometry"), 0);
	self->structure_fingerprint = text_of(spv_get(raw, "structure_fingerprint"));
	self->created_at = text_of(spv_get(raw, "created_at"));

	return self;
}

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
	const char *extractor_version, const char *created_at)
{
	struct standard_structure_manifest *manifest = standard_structure_manifest_new();
	size_t i;

	/*
	 * The three fingerprints are the point of the manifest: they say which
	 * corpus and layout these structures describe, so a later read can tell
	 * whether they still describe the current ones.
	 */

	manifest->schema_version = STANDARD_STRUCTURE_STRUCTURE_SCHEMA_VERSION;
	manifest->standard_id = standard_id;
	manifest->revision = revision;
	manifest->corpus_fingerprint = corpus_fingerprint;
	manifest->layout_fingerprint = layout_fingerprint;
	manifest->extractor_version = extractor_version;
	manifest->structure_extractor_version = STANDARD_STRUCTURE_STRUCTURE_EXTRACTOR_VERSION;
	manifest->table_count = (int64_t)structures->tables->len;
	manifest->bitfield_count = (int64_t)structures->bitfields->len;
	manifest->continuation_count = (int64_t)structures->continuations->len;

	for (i = 0; i < structures->tables->len; i++) {
		const struct standard_table_candidate *table =
			SP_VEC_AT(struct standard_table_candidate, structures->tables, i);

		manifest->warning_count += (int64_t)table->warnings->len;

		switch (table->geometry_status) {
		case GEOMETRY_STATUS_AUTO_GEOMETRY_OK:
			manifest->auto_geometry_ok++;
			break;
		case GEOMETRY_STATUS_NEEDS_REVIEW:
			manifest->needs_review++;
			break;
		case GEOMETRY_STATUS_REJECTED_GEOMETRY:
			manifest->rejected_geometry++;
			break;
		}
	}

	manifest->structure_fingerprint = standard_structure_structure_fingerprint(structures);
	manifest->created_at = !sp_empty(created_at) ? created_at : utc_now();

	return manifest;
}

/**
 * @brief The structure store over a standard store.
 *
 * @param store  The standard store holding the revisions.
 * @return The structure store.
 */

struct standard_structure_store *standard_structure_store_new(struct standard_store *store)
{
	struct standard_structure_store *self = SP_NEW(struct standard_structure_store);

	self->store = store;

	return self;
}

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
					 bool create)
{
	char *base, *path, *resolved, *base_resolved;

	base = standard_store_revision_dir(self->store, standard_id, revision, create);
	if (!base)
		return NULL;

	path = sp_path_join(base, "structures", NULL);

	if (sp_fs_exists(path) && sp_fs_is_link(path))
		return static_cast<char*>(sp_raise(&StandardStructureError, "structure path uses a symlink"));

	if (create) {
		if (sp_fs_mkdir(path, 0700, true, true) < 0 || sp_fs_chmod(path, 0700) < 0)
			return NULL;
	}

	if (sp_fs_exists(path)) {
		resolved = sp_path_resolve(path, false);
		if (!resolved)
			return NULL;

		base_resolved = sp_path_resolve(base, false);
		if (!base_resolved)
			return NULL;

		if (!sp_streq(sp_path_parent(resolved), base_resolved))
			return static_cast<char*>(sp_raise(&StandardStructureError,
					"structure path escapes its revision"));
	}

	return path;
}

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

int standard_structure_store_atomic_write(const char *path, const uint8_t *content, size_t len)
{
	char *parent = sp_path_parent(path);
	char *temporary = NULL;
	struct sp_err_state *pending;
	int handle, directory, rc = -1;

	if (sp_fs_mkdir(parent, 0700, true, true) < 0)
		return -1;

	if (sp_fs_exists(path) && sp_fs_is_link(path))
		return SP_RAISE_INT(&StandardStructureError, "refusing to replace a symlink");

	handle = sp_fs_mkstemp(".structure-", NULL, parent, &temporary);
	if (handle < 0)
		return -1;

	if (sp_fd_write_all(handle, content, len) < 0 || sp_fd_fsync(handle) < 0) {
		pending = sp_err_fetch();
		sp_fd_close(handle);
		sp_err_restore(pending);
		goto out;
	}

	if (sp_fd_close(handle) < 0)
		goto out;

	if (sp_fs_chmod(temporary, 0600) < 0 || sp_fs_replace(temporary, path) < 0)
		goto out;

	directory = sp_fd_open(parent, O_RDONLY, 0);
	if (directory < 0)
		goto out;

	if (sp_fd_fsync(directory) < 0) {
		pending = sp_err_fetch();
		sp_fd_close(directory);
		sp_err_restore(pending);
		goto out;
	}

	if (sp_fd_close(directory) < 0)
		goto out;

	rc = 0;
out:
	pending = sp_err_fetch();

	/* A failure to clean up replaces the error the write raised. */

	if (sp_fs_unlink(temporary, true) < 0)
		return -1;

	sp_err_restore(pending);

	return rc;
}

/**
 * @brief Writes a value, in canonical JSON, to a file of the structures directory.
 *
 * @param directory  The structures directory.
 * @param name       File name inside it.
 * @param value      Value to write.
 * @return 0, or -1 with a pending error.
 */

static int write_canonical(const char *directory, const char *name, const sp_val *value)
{
	struct sp_bytes content = standard_schema_canonical_json(value);

	SP_PROPAGATE(-1);

	return standard_structure_store_atomic_write(sp_path_join(directory, name, NULL),
						     content.data, content.len);
}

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
				    const struct standard_structure_set *structures)
{
	const char *values[] = {
		manifest->corpus_fingerprint, manifest->layout_fingerprint,
		manifest->structure_fingerprint,
	};
	static const char *const names[] = {
		"corpus fingerprint", "layout fingerprint", "structure fingerprint",
	};
	struct standard_ingestion_manifest *active;
	char *fingerprint, *directory;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(values); i++) {
		if (!values[i] || !sp_re_fullmatch_p(SHA256, 0, values[i]))
			return static_cast<char*>(sp_raise(&StandardStructureError,
					"%s must be a lowercase SHA-256", names[i]));
	}

	fingerprint = standard_structure_structure_fingerprint(structures);
	if (!fingerprint)
		return NULL;

	if (!sp_streq(fingerprint, manifest->structure_fingerprint))
		return static_cast<char*>(sp_raise(&StandardStructureError,
				"manifest does not describe these structures"));

	active = standard_store_verify_corpus(self->store, manifest->standard_id,
					      manifest->revision, false);
	if (!active)
		return NULL;

	if (!sp_streq(active->corpus_manifest_sha256, manifest->corpus_fingerprint))
		return static_cast<char*>(sp_raise(&StandardStructureError,
				"structures were built against a different canonical corpus"));

	directory = standard_structure_store_directory(self, manifest->standard_id,
						       manifest->revision, true);
	if (!directory)
		return NULL;

	if (write_canonical(directory, STANDARD_STRUCTURE_STORE_STRUCTURE_FILE,
			    standard_structure_set_to_val(structures)) < 0)
		return NULL;

	/* The manifest is the commit marker and is always written last. */

	if (write_canonical(directory, STANDARD_STRUCTURE_STORE_MANIFEST_FILE,
			    standard_structure_manifest_to_val(manifest)) < 0)
		return NULL;

	return directory;
}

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
	struct standard_structure_store *self, const char *standard_id, const char *revision)
{
	char *directory, *path, *text;
	sp_val *raw;

	directory = standard_structure_store_directory(self, standard_id, revision, false);
	if (!directory)
		return NULL;

	path = sp_path_join(directory, STANDARD_STRUCTURE_STORE_MANIFEST_FILE, NULL);

	if (sp_fs_is_link(path))
		return static_cast<struct standard_structure_manifest*>(sp_raise(&StandardStructureError, "structure manifest uses a symlink"));

	text = sp_fs_read_text(path);
	if (!text) {
		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();
			return static_cast<struct standard_structure_manifest*>(sp_raise(&StandardStructureError,
					"no structures for this revision"));
		}

		if (sp_err_is(&ValueError)) {
			char *message = sp_strdup(sp_err_msg());

			sp_err_clear();
			return static_cast<struct standard_structure_manifest*>(sp_raise(&StandardStructureError,
					"structure manifest is unreadable: %s", message));
		}

		return NULL;
	}

	raw = sp_json_loads(text);
	if (!raw && sp_err()) {
		if (sp_err_is(&ValueError)) {
			char *message = sp_strdup(sp_err_msg());

			sp_err_clear();
			return static_cast<struct standard_structure_manifest*>(sp_raise(&StandardStructureError,
					"structure manifest is unreadable: %s", message));
		}

		return NULL;
	}

	return standard_structure_manifest_from_val(raw);
}

/**
 * @brief Reads the stored structure file, turning a read failure into a refusal.
 *
 * NULL is a valid result (a file holding null): test sp_err() after the call.
 *
 * @param path  The structure file.
 * @return The parsed content.
 * @exception StandardStructureError when the file is missing or not valid JSON.
 */

static sp_val *read_structures(const char *path)
{
	char *text = sp_fs_read_text(path);
	sp_val *value = NULL;

	if (text)
		value = sp_json_loads(text);

	if (sp_err() && (sp_err_is(&FileNotFoundError) || sp_err_is(&ValueError))) {
		char *message = sp_strdup(sp_err_msg());

		sp_err_clear();
		return static_cast<sp_val*>(sp_raise(&StandardStructureError, "structures are unreadable: %s", message));
	}

	return value;
}

/**
 * @brief Whether the layout fingerprint on disk is the one the manifest pinned.
 *
 * @param current  The "layout_fingerprint" value of the layout artifact.
 * @param pinned   The manifest's layout fingerprint; NULL when it holds none.
 * @return true when both are absent or both are the same text.
 */

static bool layout_matches(const sp_val *current, const char *pinned)
{
	if (spv_is_none(current))
		return pinned == NULL;

	return spv_is_str(current) && pinned && sp_streq(spv_as_str(current), pinned);
}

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
				  struct standard_structure_manifest **manifest_out,
				  sp_val **structures_out)
{
	struct standard_structure_manifest *manifest;
	struct standard_ingestion_manifest *active;
	char *directory, *path, *revision_dir, *layout, *text;
	sp_val *structures, *parsed, *current;

	manifest = standard_structure_store_load_manifest(self, standard_id, revision);
	if (!manifest)
		return -1;

	directory = standard_structure_store_directory(self, standard_id, revision, false);
	if (!directory)
		return -1;

	path = sp_path_join(directory, STANDARD_STRUCTURE_STORE_STRUCTURE_FILE, NULL);

	if (sp_fs_is_link(path))
		return SP_RAISE_INT(&StandardStructureError, "structure file uses a symlink");

	structures = read_structures(path);
	SP_PROPAGATE(-1);

	/*
	 * Both inputs are re-checked, because either changing invalidates the
	 * geometry: the corpus is what was read, the layout is how it was read.
	 */

	active = standard_store_verify_corpus(self->store, standard_id, revision, false);
	if (!active)
		return -1;

	if (!sp_streq(manifest->corpus_fingerprint, active->corpus_manifest_sha256))
		return SP_RAISE_INT(&StandardStructureError,
				    "structures are stale: the canonical corpus has changed");

	revision_dir = standard_store_revision_dir(self->store, standard_id, revision, false);
	if (!revision_dir)
		return -1;

	layout = sp_path_join(revision_dir, "layout.json", NULL);

	if (sp_fs_is_file(layout) && !sp_fs_is_link(layout)) {
		text = sp_fs_read_text(layout);
		if (!text)
			return -1;

		parsed = sp_json_loads(text);
		SP_PROPAGATE(-1);

		if (!spv_is_dict(parsed))
			return SP_RAISE_INT(&AttributeError, "'%s' object has no attribute 'get'",
					    spv_is_list(parsed) ? "list" :
					    spv_is_str(parsed) ? "str" :
					    spv_is_bool(parsed) ? "bool" :
					    spv_is_int(parsed) ? "int" :
					    spv_is_float(parsed) ? "float" : "NoneType");

		current = spv_get(parsed, "layout_fingerprint");

		if (!layout_matches(current, manifest->layout_fingerprint))
			return SP_RAISE_INT(&StandardStructureError,
					    "structures are stale: the layout artifact has changed");
	}

	if (!spv_is_dict(structures) || !spv_has(structures, "tables"))
		return SP_RAISE_INT(&StandardStructureError, "structure file is malformed");

	if (manifest_out)
		*manifest_out = manifest;

	if (structures_out)
		*structures_out = structures;

	return 0;
}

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
				     const char *standard_id, const char *revision)
{
	/*
	 * A full load is the only honest test: every staleness check lives
	 * there, and a cheaper probe would report READY on stale geometry.
	 */

	if (standard_structure_store_load(self, standard_id, revision, NULL, NULL) < 0) {
		if (sp_err_is(&StandardStructureError) || sp_err_is(&StandardStoreError) ||
		    sp_err_is(&FileNotFoundError)) {
			char *reason = sp_fmt("UNAVAILABLE (%s)", sp_err_msg());

			sp_err_clear();
			return reason;
		}

		return NULL;
	}

	return sp_strdup("READY");
}
