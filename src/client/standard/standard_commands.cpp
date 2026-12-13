/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Strict operator-only `/standard` control plane.
 *
 * Ingestion, binding, rebuilds and human approvals; never a model tool.
 */

#include <client/standard/standard_commands.h>

#include <common/sp_fs.h>
#include <common/sp_shlex.h>
#include <common/sp_time.h>
#include <client/standard/standard_approval_history.h>
#include <client/standard/standard_crossrefs.h>
#include <client/standard/standard_ingest.h>
#include <client/standard/standard_profiles.h>
#include <client/standard/standard_prose_range.h>
#include <client/standard/standard_retrieval.h>
#include <client/standard/standard_review.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_semantic.h>
#include <client/standard/standard_semantic_store.h>
#include <client/standard/standard_store.h>
#include <client/standard/standard_structure.h>
#include <client/standard/standard_structure_store.h>
#include <client/standard/standard_tools.h>
#include <client/standard/standard_vector_index.h>

SP_EXC_DEFINE(StandardCommandError, ValueError);

/**
 * @brief Writes a value the way str() writes it.
 *
 * @param v  Value; NULL is None.
 * @return The text.
 */

static const char *text_of(const sp_val *v)
{
	if (spv_is_str(v))
		return spv_as_str(v);

	return spv_to_str(v);
}

/**
 * @brief Writes an optional text the way str() writes it.
 *
 * @param s  Text; NULL is None.
 * @return The text, or "None".
 */

static const char *text_or_none(const char *s)
{
	return s ? s : "None";
}

/**
 * @brief Gives the first text unless it is empty, as `a or b` does.
 *
 * @param a  Preferred text.
 * @param b  Fallback.
 * @return a or b.
 */

static const char *or_str(const char *a, const char *b)
{
	return sp_empty(a) ? b : a;
}

/**
 * @brief Gives the current UTC time, to the second.
 *
 * @return "YYYY-MM-DDTHH:MM:SS+00:00".
 */

static char *now(void)
{
	return sp_datetime_now_iso(true, "seconds");
}

/**
 * @brief Raises a StandardCommandError that wraps the pending error.
 *
 * @param prefix  Text put before the pending error's message.
 * @return Always NULL, with the StandardCommandError pending.
 */

static void *wrap_error(const char *prefix)
{
	const char *message = sp_err_msg();

	sp_err_clear();

	return sp_raise(&StandardCommandError, "%s%s", prefix, message);
}

/**
 * @brief Tells whether two bindings name the same canonical source.
 *
 * @param a  First binding.
 * @param b  Second binding.
 * @return true when the PDF and the corpus manifest agree.
 */

static bool same_source(const struct standard_binding *a, const struct standard_binding *b)
{
	return sp_streq(a->pdf_sha256, b->pdf_sha256) &&
	       sp_streq(a->corpus_manifest_sha256, b->corpus_manifest_sha256);
}

/**
 * @brief Gives the retrieval identity a binding is held to.
 *
 * @param binding  Binding.
 * @return Its retrieval fingerprint, else its lexical index fingerprint.
 */

static const char *retrieval_identity(const struct standard_binding *binding)
{
	return or_str(binding->retrieval_fingerprint, binding->index_fingerprint);
}

/**
 * @brief Creates the operator of one store.
 *
 * No progress callback is set and nothing is selected yet; a caller that
 * wants phases reported assigns `progress` and `progress_ctx`.
 *
 * @param store  Store holding the ingested standards.
 * @return The operator.
 */

struct standard_operator *standard_operator_new(struct standard_store *store)
{
	struct standard_operator *self = SP_NEW(struct standard_operator);

	self->store = store;
	self->active_path = sp_path_join(store->root, ".active-binding.json", NULL);
	self->progress = NULL;
	self->progress_ctx = NULL;
	self->selected_this_session = false;

	return self;
}

/**
 * @brief Reads the binding file as it is, with nothing verified.
 *
 * @param self  The operator.
 * @return The document; an empty dict when it is absent, not JSON or not an
 *         object; NULL with a pending error.
 * @exception OSError when the file exists and cannot be read.
 */

static sp_val *read_raw(struct standard_operator *self)
{
	char *text = sp_fs_read_text(self->active_path);
	sp_val *raw = text ? sp_json_loads(text) : NULL;

	if (sp_err()) {
		if (!sp_err_is(&FileNotFoundError) && !sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return spv_dict();
	}

	return spv_is_dict(raw) ? raw : spv_dict();
}

/**
 * @brief Writes the binding file durably, then renames it into place.
 *
 * A crash leaves either the old binding or the new one, never a truncated
 * file.
 *
 * @param path     The binding file.
 * @param content  Bytes to write.
 * @param len      Their length.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the file cannot be written.
 */

static int atomic_write(const char *path, const uint8_t *content, size_t len)
{
	char *temporary = NULL;
	int fd = sp_fs_mkstemp(".binding-", NULL, sp_path_parent(path), &temporary);
	int rc = -1;

	if (fd < 0)
		return -1;

	if (sp_fd_write_all(fd, content, len) < 0 || sp_fd_fsync(fd) < 0) {
		sp_fd_close(fd);
		goto out;
	}

	if (sp_fd_close(fd) < 0 || sp_fs_chmod(temporary, 0600) < 0 ||
	    sp_fs_replace(temporary, path) < 0)
		goto out;

	rc = 0;
out:
	{
		struct sp_err_state *state = sp_err_fetch();

		/* Already gone on the success path, where the rename consumed it. */

		if (sp_fs_unlink(temporary, true) < 0)
			sp_err_clear();

		sp_err_restore(state);
	}

	return rc;
}

/**
 * @brief Writes a document to the binding file in canonical form.
 *
 * @param self      The operator.
 * @param document  The binding document.
 * @return 0, or -1 with a pending error.
 */

static int write_document(struct standard_operator *self, const sp_val *document)
{
	struct sp_bytes bytes = standard_schema_canonical_json(document);

	if (!bytes.data)
		return -1;

	return atomic_write(self->active_path, bytes.data, bytes.len);
}

/**
 * @brief Records a binding as the active one.
 *
 * Rebinding the active standard keeps its companions, except the one that
 * has just become active.
 *
 * @param self        The operator.
 * @param binding     The active binding.
 * @param companions  Vector of struct standard_binding *; NULL keeps the
 *                    companions already recorded.
 * @return 0, or -1 with a pending error.
 */

static int write_active(struct standard_operator *self, const struct standard_binding *binding,
			const struct sp_vec *companions)
{
	sp_val *kept = spv_list(), *document;

	if (!companions) {
		sp_val *raw = read_raw(self), *recorded;

		if (!raw)
			return -1;

		recorded = spv_get(raw, "companions");

		for (size_t i = 0; spv_is_list(recorded) && i < spv_len(recorded); i++) {
			sp_val *item = spv_at(recorded, (int64_t)i);

			if (spv_is_dict(item) &&
			    !sp_streq(spv_as_str(spv_get(item, "standard_id")),
				      binding->standard_id))
				spv_append(kept, item);
		}
	} else {
		for (size_t i = 0; i < companions->len; i++)
			spv_append(kept, standard_binding_to_val(static_cast<const struct standard_binding*>(companions->items[i])));
	}

	document = spv_dict_of("schema_version", spv_int(1),
			       "active", standard_binding_to_val(binding), NULL);

	if (spv_len(kept))
		spv_set(document, "companions", kept);

	return write_document(self, document);
}

/**
 * @brief Registers the role taxonomy a standard ships in its store, if any.
 *
 * Best effort: a standard with no profile keeps the conventional reading.
 *
 * @param self     The operator.
 * @param binding  The binding whose standard is registered.
 * @return 0, or -1 with a pending error.
 */

static int register_profile(struct standard_operator *self,
			    const struct standard_binding *binding)
{
	standard_profiles_register_for(self->store, binding->standard_id, binding->revision);

	return sp_err() ? -1 : 0;
}

/**
 * @brief Gives the active binding, verified against the store.
 *
 * A corpus that moved under the binding is refused; a retrieval fingerprint
 * that moved over an unchanged corpus is refreshed in the binding file. The
 * role taxonomy the standard ships is registered on the way.
 *
 * @param self  The operator.
 * @return The current binding; NULL when none is bound, and NULL with a
 *         pending error on failure (test sp_err()).
 * @exception StandardCommandError when the binding file is invalid or the
 *            canonical source changed.
 */

struct standard_binding *standard_operator_active_binding(struct standard_operator *self)
{
	struct standard_binding *persisted, *current;
	char *text;
	sp_val *raw;

	if (!sp_fs_exists(self->active_path))
		return NULL;

	text = sp_fs_read_text(self->active_path);
	raw = text ? sp_json_loads(text) : NULL;

	if (sp_err())
		goto invalid;

	if (!spv_is_dict(raw)) {
		sp_raise(&AttributeError, "'%s' object has no attribute 'get'",
			 spv_is_list(raw) ? "list" : spv_is_str(raw) ? "str" :
			 spv_is_none(raw) ? "NoneType" : spv_is_bool(raw) ? "bool" :
			 spv_is_int(raw) ? "int" : "float");
		goto invalid;
	}

	if (!spv_get(raw, "active"))
		return NULL;

	persisted = standard_binding_from_val(spv_get(raw, "active"));

	if (!persisted)
		goto invalid;

	current = standard_store_binding(self->store, persisted->standard_id, persisted->revision,
					 persisted->bound_at);

	if (!current)
		goto invalid;

	/*
	 * The binding names the exact bytes it was made against: silently
	 * rebinding would hide a source change.
	 */

	if (!same_source(persisted, current))
		return static_cast<struct standard_binding*>(sp_raise(&StandardCommandError,
				"active standard canonical source changed; rebind refused"));

	/*
	 * Indexes may legitimately be rebuilt over an unchanged corpus, so a
	 * moved retrieval fingerprint is refreshed in place rather than refused.
	 */

	if (!sp_streq(retrieval_identity(persisted), retrieval_identity(current)) &&
	    write_active(self, current, NULL) < 0)
		return NULL;

	if (register_profile(self, current) < 0)
		return NULL;

	return current;

invalid:
	if (!sp_err_is(&Exception))
		return NULL;

	return static_cast<struct standard_binding*>(wrap_error("active standard binding is invalid: "));
}

/**
 * @brief Binds one stored standard as the active one.
 *
 * Companions already bound are kept, except the one that becomes active.
 *
 * @param self         The operator.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return The new binding; NULL with a pending error on failure.
 * @exception StandardStoreError when the store cannot bind that revision.
 * @exception FileNotFoundError when the revision is not in the store.
 */

struct standard_binding *standard_operator_use(struct standard_operator *self,
					       const char *standard_id, const char *revision)
{
	struct standard_binding *binding = standard_store_binding(self->store, standard_id,
								  revision, now());

	if (!binding || write_active(self, binding, NULL) < 0 ||
	    register_profile(self, binding) < 0)
		return NULL;

	self->selected_this_session = true;

	return binding;
}

/**
 * @brief Gives the standards bound beside the active one, each verified.
 *
 * A companion is read, searched and cited like the active standard and is
 * held to the same rule: a corpus that moved underneath it is refused.
 *
 * @param self  The operator.
 * @return Vector of `struct standard_binding *`, possibly empty; NULL with a
 *         pending error on failure.
 * @exception StandardCommandError when a companion binding is invalid or its
 *            canonical source changed.
 */

struct sp_vec *standard_operator_companion_bindings(struct standard_operator *self)
{
	struct sp_vec *companions = sp_vec_new();
	sp_val *raw = read_raw(self), *recorded;

	if (!raw)
		return NULL;

	recorded = spv_get(raw, "companions");

	for (size_t i = 0; spv_is_list(recorded) && i < spv_len(recorded); i++) {
		struct standard_binding *persisted, *current = NULL;

		persisted = standard_binding_from_val(spv_at(recorded, (int64_t)i));

		if (persisted)
			current = standard_store_binding(self->store, persisted->standard_id,
							 persisted->revision, persisted->bound_at);

		if (!current) {
			if (!sp_err_is(&Exception))
				return NULL;

			return static_cast<struct sp_vec*>(wrap_error("companion standard binding is invalid: "));
		}

		if (!same_source(persisted, current))
			return static_cast<struct sp_vec*>(sp_raise(&StandardCommandError,
					"companion standard %s canonical source changed; rebind "
					"refused", persisted->standard_id));

		if (register_profile(self, current) < 0)
			return NULL;

		sp_vec_push(companions, current);
	}

	return companions;
}

/**
 * @brief Binds one more standard beside the active one.
 *
 * @param self         The operator.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return The companion's binding; NULL with a pending error on failure.
 * @exception StandardCommandError when nothing is active, or when the
 *            standard named is the active one.
 * @exception StandardStoreError when the store cannot bind that revision.
 */

struct standard_binding *standard_operator_add_companion(struct standard_operator *self,
							 const char *standard_id,
							 const char *revision)
{
	struct standard_binding *active = standard_operator_active_binding(self);
	struct standard_binding *binding;
	struct sp_vec *companions, *kept;

	if (!active) {
		if (sp_err())
			return NULL;

		return static_cast<struct standard_binding*>(sp_raise(&StandardCommandError,
				"no active standard: bind one with /standard use first"));
	}

	if (sp_streq(standard_id, active->standard_id))
		return static_cast<struct standard_binding*>(sp_raise(&StandardCommandError, "%s is already the active standard",
				standard_id));

	binding = standard_store_binding(self->store, standard_id, revision, now());

	if (!binding)
		return NULL;

	companions = standard_operator_companion_bindings(self);

	if (!companions)
		return NULL;

	kept = sp_vec_new();

	for (size_t i = 0; i < companions->len; i++) {
		struct standard_binding *item = static_cast<struct standard_binding*>(companions->items[i]);

		if (!sp_streq(item->standard_id, standard_id))
			sp_vec_push(kept, item);
	}

	sp_vec_push(kept, binding);

	if (write_active(self, active, kept) < 0 || register_profile(self, binding) < 0)
		return NULL;

	self->selected_this_session = true;

	return binding;
}

/**
 * @brief Unbinds one companion standard.
 *
 * @param self         The operator.
 * @param standard_id  Identifier of the companion.
 * @return true when it was bound and is no longer; false when nothing is
 *         active or it was not a companion, and false with a pending error
 *         on failure (test sp_err()).
 * @exception StandardCommandError when a binding is invalid.
 */

bool standard_operator_drop_companion(struct standard_operator *self, const char *standard_id)
{
	struct standard_binding *active = standard_operator_active_binding(self);
	struct sp_vec *companions, *kept;

	if (sp_err())
		return false;

	companions = standard_operator_companion_bindings(self);

	if (!companions)
		return false;

	kept = sp_vec_new();

	for (size_t i = 0; i < companions->len; i++) {
		struct standard_binding *item = static_cast<struct standard_binding*>(companions->items[i]);

		if (!sp_streq(item->standard_id, standard_id))
			sp_vec_push(kept, item);
	}

	if (!active || kept->len == companions->len)
		return false;

	return write_active(self, active, kept) == 0;
}

/**
 * @brief Gives the active binding as a session carries it.
 *
 * @param self  The operator.
 * @return The binding as a dict, with a "companions" list when there are
 *         any; NULL when none is bound, and NULL with a pending error on
 *         failure (test sp_err()).
 * @exception StandardCommandError when a binding is invalid.
 */

sp_val *standard_operator_session_binding(struct standard_operator *self)
{
	struct standard_binding *active = standard_operator_active_binding(self);
	struct sp_vec *companions;
	sp_val *payload;

	if (!active)
		return NULL;

	payload = standard_binding_to_val(active);
	companions = standard_operator_companion_bindings(self);

	if (!companions)
		return NULL;

	if (companions->len) {
		sp_val *list = spv_list();

		for (size_t i = 0; i < companions->len; i++)
			spv_append(list, standard_binding_to_val(static_cast<const struct standard_binding*>(companions->items[i])));

		spv_set(payload, "companions", list);
	}

	return payload;
}

/**
 * @brief Explains a binding the store can no longer honour, without guessing.
 *
 * Reports what the binding file names and, best effort, what the store still
 * holds for that revision with the commands that recover it.
 *
 * @param self    The operator.
 * @param reason  Message of the StandardCommandError that refused the binding.
 * @return The status text, one fact per line. Never fails.
 */

char *standard_operator_stale_binding_status(struct standard_operator *self,
					     const char *reason)
{
	struct sp_strv *lines = sp_strv_of("Active standard: unavailable",
					   sp_fmt("Reason: %s", reason), NULL);
	struct standard_binding *persisted = NULL;
	struct standard_ingestion_manifest *current;
	const char *state;
	char *text;
	sp_val *raw = NULL;

	/*
	 * The binding file is already known to be unusable; if it cannot even
	 * be parsed there is nothing further to report.
	 */

	text = sp_fs_read_text(self->active_path);

	if (text)
		raw = sp_json_loads(text);

	if (spv_is_dict(raw) && spv_has(raw, "active"))
		persisted = standard_binding_from_val(spv_get(raw, "active"));

	if (!persisted) {
		sp_err_clear();

		return sp_join("\n", lines);
	}

	sp_strv_push(lines, sp_fmt("Bound: %s %s", persisted->standard_id, persisted->revision));
	sp_strv_push(lines, sp_fmt("Bound corpus: %s", persisted->corpus_manifest_sha256));

	/*
	 * Whatever the store still holds for that revision is best-effort
	 * context for the operator, so a second failure stays silent.
	 */

	current = standard_store_load_manifest(self->store, persisted->standard_id,
					       persisted->revision);

	if (current) {
		sp_strv_push(lines, sp_fmt("Active corpus: %s", current->corpus_manifest_sha256));
		sp_strv_push(lines, sp_fmt("Extractor: %s", current->extractor_version));
		state = standard_store_index_state(self->store, persisted->standard_id,
						   persisted->revision);

		if (state) {
			sp_strv_push(lines, sp_fmt("Retrieval indexes: %s", state));
			sp_strv_push(lines, sp_fmt("Recover with: /standard rebuild %s %s then "
						   "/standard use %s %s",
						   persisted->standard_id, persisted->revision,
						   persisted->standard_id, persisted->revision));
		}
	}

	sp_err_clear();

	return sp_join("\n", lines);
}

/**
 * @brief Summarises the candidate corpora awaiting review, on one line.
 *
 * @param self         The operator.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return "Candidates: none" or the list of candidate identifiers; NULL with
 *         a pending error on failure.
 * @exception StandardStoreError when the revision cannot be listed.
 */

char *standard_operator_candidate_summary(struct standard_operator *self,
					  const char *standard_id, const char *revision)
{
	struct sp_strv *names = standard_store_list_candidates(self->store, standard_id, revision);

	if (!names)
		return NULL;

	if (!names->len)
		return sp_strdup("Candidates: none");

	return sp_fmt("Candidates: %s (awaiting operator review)", sp_join(", ", names));
}

/**
 * @brief Reads `d.get(name, '?')` and writes it as str() does.
 *
 * @param d     Dict to read.
 * @param name  Key.
 * @return The value as text, or "?" when absent.
 */

static const char *get_or_ask(const sp_val *d, const char *name)
{
	return spv_has(d, name) ? text_of(spv_get(d, name)) : "?";
}

/**
 * @brief Reads `d.get(name, {})`.
 *
 * @param d     Dict to read.
 * @param name  Key.
 * @return The value, or an empty dict when absent.
 */

static sp_val *get_dict(const sp_val *d, const char *name)
{
	return spv_has(d, name) ? spv_get(d, name) : spv_dict();
}

/**
 * @brief Gives a metadata-only old-versus-candidate summary of one candidate.
 *
 * A candidate that cannot be loaded is reported as unreadable, with the
 * error, instead of failing.
 *
 * @param self          The operator.
 * @param standard_id   Identifier of the stored standard.
 * @param revision      Its revision.
 * @param candidate_id  Candidate to report.
 * @return The indented report.
 */

char *standard_operator_candidate_report(struct standard_operator *self,
					 const char *standard_id, const char *revision,
					 const char *candidate_id)
{
	struct standard_ingestion_manifest *manifest = NULL;
	sp_val *diagnostics = NULL, *comparison, *old, *new_, *ids;
	struct sp_strv *lines;

	static const char *const pairs[][2] = {
		{ "units", "unit_count" },
		{ "distinct sections", "distinct_sections" },
		{ "invalid section ids", "invalid_section_ids" },
		{ "units on invalid sections", "units_on_invalid_sections" },
		{ "backwards transitions", "backwards_transitions" },
		{ "duplicate section anchors", "duplicate_section_anchors" },
		{ "contents entries", "toc_entry_units" },
		{ "page furniture", "page_furniture_units" },
		{ "columnar units", "columnar_units" },
		{ "structured review", "structured_review_units" },
		{ "retrievable units", "retrievable_units" },
	};

	if (standard_store_load_candidate(self->store, standard_id, revision, candidate_id,
					  &manifest, NULL) == 0)
		diagnostics = standard_store_load_candidate_diagnostics(self->store, standard_id,
									revision, candidate_id);

	if (!diagnostics) {
		char *line = sp_fmt("  %s: unreadable (%s: %s)", candidate_id, sp_err_type()->name,
				    sp_err_msg());

		sp_err_clear();

		return line;
	}

	comparison = get_dict(diagnostics, "comparison");
	old = get_dict(comparison, "old");
	new_ = get_dict(comparison, "candidate");
	ids = get_dict(comparison, "source_ids");
	lines = sp_strv_of(sp_fmt("  %s", candidate_id),
			   sp_fmt("    corpus: %s", manifest->corpus_manifest_sha256),
			   sp_fmt("    extractor: %s -> %s",
				  text_of(spv_get(diagnostics, "active_extractor_version")),
				  manifest->extractor_version), NULL);

	for (size_t i = 0; i < SP_ARRAY_LEN(pairs); i++)
		sp_strv_push(lines, sp_fmt("    %s: %s -> %s", pairs[i][0],
					   get_or_ask(old, pairs[i][1]),
					   get_or_ask(new_, pairs[i][1])));

	sp_strv_push(lines, sp_fmt("    source ids retained/removed/added: %s/%s/%s",
				   get_or_ask(ids, "retained"), get_or_ask(ids, "removed"),
				   get_or_ask(ids, "added")));
	sp_strv_push(lines, sp_fmt("    layout artifact: %s",
				   text_of(spv_get(diagnostics, "layout_artifact_present"))));
	sp_strv_push(lines, "    review status: READY_FOR_OPERATOR_REVIEW");

	return sp_join("\n", lines);
}

/**
 * @brief Clears the binding: the file then records no active standard.
 *
 * @param self  The operator.
 * @return 0, or -1 with a pending error.
 * @exception OSError when the binding file cannot be written.
 */

int standard_operator_unbind(struct standard_operator *self)
{
	return write_document(self, spv_dict_of("schema_version", spv_int(1), "active", NULL,
						NULL));
}

/**
 * @brief Names the active standard and its companions, as recorded.
 *
 * Nothing is verified, so nothing slow runs: the binding file is read and
 * that is all.
 *
 * @param self  The operator.
 * @return Vector of `struct standard_operator_bound_name *`, the active one
 *         first; NULL with a pending error on failure.
 * @exception OSError when the binding file exists and cannot be read.
 */

struct sp_vec *standard_operator_bound_names(struct standard_operator *self)
{
	sp_val *raw = read_raw(self), *entries, *companions;
	struct sp_vec *names = sp_vec_new();

	if (!raw)
		return NULL;

	entries = spv_list_of(1, spv_get(raw, "active"));
	companions = spv_get(raw, "companions");

	if (spv_is_list(companions))
		spv_extend(entries, companions);

	for (size_t i = 0; i < spv_len(entries); i++) {
		sp_val *item = spv_at(entries, (int64_t)i);
		struct standard_operator_bound_name *name;

		if (!spv_is_dict(item) || !spv_truthy(spv_get(item, "standard_id")))
			continue;

		name = SP_NEW(struct standard_operator_bound_name);
		name->standard_id = text_of(spv_get(item, "standard_id"));
		name->revision = text_of(spv_get(item, "revision"));
		sp_vec_push(names, name);
	}

	return names;
}

/** Every operator action, with the arguments it takes. */

static const struct standard_commands_action standard_actions[] = {
	{ "list", "" },
	{ "ingest", "<pdf> --id <id> --revision <revision> [--retain-pdf] "
		    "[--origin LICENSED_STANDARD|PUBLIC] [--allow-offload]" },
	{ "use", "<id> <revision>" },
	{ "add", "<id> <revision>" },
	{ "drop", "<id>" },
	{ "status", "" },
	{ "rebuild", "[<id> <revision>] [--allow-offload]" },
	{ "retrieval", "[<id> <revision>] [lexical|vector|hybrid] [--completion <n>]" },
	{ "unbind", "" },
	{ "verify", "[<id> <revision>]" },
	{ "candidates", "[<id> <revision>]" },
	{ "promote-candidate", "<id> <revision> <candidate-id>" },
	{ "approve", "<id> <revision> [<reviewer>]" },
	{ "approve-bitfield", "<id> <revision> <candidate-id> <verdict> <role,role,...> "
			      "[--accept-link <link-id>[=ROLE]] [--decline-link <link-id>] "
			      "[<packet-identity>]" },
	{ "approval-history", "<id> <revision> [<candidate-id>]" },
	{ "migrate-approval-history", "<id> <revision> [--apply]" },
	{ "build-structure", "[<id> <revision>]" },
	{ NULL, NULL },
};

/**
 * @brief Every operator action the handler implements, in help order.
 *
 * The usage string and the help listing are both rendered from this table,
 * so an action cannot be handled and go missing from the help.
 *
 * @return The table, ended by an entry whose name is NULL.
 */

const struct standard_commands_action *standard_commands_standard_actions(void)
{
	return standard_actions;
}

/**
 * @brief Gives the one-line usage of `/standard`.
 *
 * @return "usage: /standard " followed by the action names joined by "|".
 */

char *standard_commands_standard_usage(void)
{
	struct sp_strv *names = sp_strv_new();

	for (const struct standard_commands_action *a = standard_actions; a->name; a++)
		sp_strv_push(names, a->name);

	return sp_fmt("usage: /standard %s", sp_join("|", names));
}

/**
 * @brief Gives the operator actions for the interactive help.
 *
 * @return One "  /standard <name> <arguments>" line per action, to print
 *         verbatim.
 */

struct sp_strv *standard_commands_standard_help_lines(void)
{
	struct sp_strv *lines = sp_strv_new();

	for (const struct standard_commands_action *a = standard_actions; a->name; a++) {
		if (*a->arguments)
			sp_strv_push(lines, sp_fmt("  /standard %s %s", a->name, a->arguments));
		else
			sp_strv_push(lines, sp_fmt("  /standard %s", a->name));
	}

	return lines;
}

/**
 * @brief Says how a document is searched right now, and who decided it.
 *
 * The document records its own setting; a session variable may still
 * override it, and the summary names the override so it cannot go unseen.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return "<mode>, completion <n> (<origin>)", or "UNAVAILABLE (<reason>)"
 *         when the store cannot read the settings; NULL with a pending error
 *         on failure.
 * @exception StandardConfigurationError when SPEAR_STANDARD_RETRIEVAL_MODE
 *            names no retrieval mode.
 */

char *standard_commands_retrieval_summary(struct standard_store *store,
					  const char *standard_id, const char *revision)
{
	sp_val *declared = standard_store_load_retrieval_settings(store, standard_id, revision);
	sp_val *mode_value, *recorded;
	const char *mode, *env_completion, *env_mode, *origin;
	struct sp_strv *overrides = sp_strv_new();
	int64_t completion = 0;

	if (!declared) {
		const char *message;

		if (!sp_err_is(&StandardStoreError))
			return NULL;

		message = sp_err_msg();
		sp_err_clear();

		return sp_fmt("UNAVAILABLE (%s)", message);
	}

	mode_value = spv_get(declared, "mode");
	mode = standard_tools_configured_mode(spv_truthy(mode_value) ? text_of(mode_value) : NULL);

	if (!mode)
		return NULL;

	env_completion = sp_strip(sp_env_get("SPEAR_STANDARD_EVIDENCE_COMPLETION", ""));
	env_mode = sp_strip(sp_env_get("SPEAR_STANDARD_RETRIEVAL_MODE", ""));

	if (*env_completion) {
		if (sp_parse_int(env_completion, &completion))
			completion = completion > 0 ? completion : 0;
		else
			completion = 0;
	} else {
		recorded = spv_get(declared, "evidence_completion");

		if (spv_is_str(recorded)) {
			if (!sp_parse_int(spv_as_str(recorded), &completion))
				completion = 0;
		} else {
			completion = spv_as_int(recorded, 0);
		}
	}

	if (*env_mode)
		sp_strv_push(overrides, "SPEAR_STANDARD_RETRIEVAL_MODE");

	if (*env_completion)
		sp_strv_push(overrides, "SPEAR_STANDARD_EVIDENCE_COMPLETION");

	if (overrides->len)
		origin = sp_fmt("overridden by %s", sp_join(", ", overrides));
	else if (spv_len(declared))
		origin = "set for this document";
	else
		origin = "default";

	return sp_fmt("%s, completion %lld (%s)", mode, (long long)completion, origin);
}

/**
 * @brief Builds the vector index; its absence degrades retrieval, never fails a rebuild.
 *
 * The offload disclosure is written here and not by the index builder: it
 * is a fact about an operator decision, not about the index.
 *
 * @param op             The operator.
 * @param standard_id    Standard identifier.
 * @param revision       Revision label.
 * @param allow_offload  The operator allows a licensed corpus to leave the machine.
 * @param error          Receives why no index was built; NULL when none is configured.
 * @return The manifest; NULL when not built (see `error`), and NULL with a
 *         pending error on failure.
 */

static struct standard_vector_index_manifest *build_vector_index(struct standard_operator *op,
								  const char *standard_id,
								  const char *revision,
								  bool allow_offload,
								  const char **error)
{
	struct standard_ingestion_manifest *source;
	struct local_standard_embedder *embedder;
	struct standard_vector_index_manifest *manifest;
	const char *origin;

	*error = NULL;
	source = standard_store_load_manifest(op->store, standard_id, revision);

	if (!source)
		return NULL;

	origin = source->source_origin;
	standard_progress_report(op->progress, op->progress_ctx, "preparing embedder", NULL, NULL);
	embedder = standard_vector_index_configured_embedder(origin, allow_offload);

	if (!embedder) {
		if (!sp_err())
			return NULL;

		goto failed;
	}

	/*
	 * Embedding a whole corpus on this machine's CPU saturates it for what
	 * the GPU host does in seconds: skipped unless a device was named.
	 */

	if (!embedder->target &&
	    sp_streq(sp_env_get("SPEAR_STANDARD_EMBED_DEVICE", "cpu"), "cpu")) {
		*error = "not built: this would embed the corpus on the local CPU (set "
			 "SPEAR_STANDARD_EMBED_DEVICE, or for a licensed standard pass "
			 "--allow-offload)";

		return NULL;
	}

	manifest = standard_vector_index_rebuild_vector_index(op->store, standard_id, revision,
							      embedder, NULL, op->progress,
							      op->progress_ctx);

	if (!manifest)
		goto failed;

	if (!sp_empty(embedder->target) &&
	    sp_streq(origin, STANDARD_VECTOR_INDEX_LICENSED_ORIGIN) &&
	    standard_vector_index_record_offload_disclosure(
		    op->store, standard_id, revision, embedder->target,
		    manifest->indexed_source_count, manifest->embedding_model_id, NULL) < 0)
		return NULL;

	return manifest;

failed:
	if (!sp_err_is(&RuntimeError) && !sp_err_is(&ValueError))
		return NULL;

	*error = sp_err_msg();
	sp_err_clear();

	return NULL;
}

/** Actions whose first two arguments are <id> <revision> of a stored document. */

static const char *const targeted_actions[] = {
	"use", "rebuild", "verify", "candidates", "promote-candidate", "approve",
	"approve-bitfield", "approval-history", "migrate-approval-history",
	"build-structure", "retrieval",
};

/**
 * @brief Gives the sorted distinct values that start with a prefix.
 *
 * @param values  Candidate values.
 * @param text    Prefix typed so far.
 * @return The completions.
 */

static struct sp_strv *starting(const struct sp_strv *values, const char *text)
{
	struct sp_set *found = sp_set_new();

	for (size_t i = 0; i < values->len; i++) {
		if (sp_startswith(values->items[i], text))
			sp_set_add(found, values->items[i]);
	}

	return sp_set_sorted(found);
}

/**
 * @brief Gives the candidates for the word being typed after `/standard`.
 *
 * Identifiers and revisions come from the store. A path (ingest) is left to
 * the caller, which knows the filesystem; only what is a property of the
 * command is returned.
 *
 * @param words  Complete words before the one being typed, `/standard`
 *               itself excluded.
 * @param text   Start of the word being typed; "" when nothing is typed yet.
 * @param store  Store listing the ingested standards.
 * @return The sorted candidates that start with `text`, possibly none; NULL
 *         with a pending error on failure.
 */

struct sp_strv *standard_commands_complete_standard(const struct sp_strv *words,
						    const char *text,
						    struct standard_store *store)
{
	const struct sp_strv *modes = standard_store_retrieval_modes();
	struct sp_strv *values = sp_strv_new(), *args, *positional;
	struct sp_vec *stored;
	const char *action, *last;
	bool targeted = false;

	if (!words->len) {
		for (const struct standard_commands_action *a = standard_actions; a->name; a++)
			sp_strv_push(values, a->name);

		return starting(values, text);
	}

	action = words->items[0];
	args = sp_strv_slice(words, 1, SP_END);
	last = args->len ? args->items[args->len - 1] : NULL;
	stored = standard_store_list_standards(store);

	if (!stored) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();
		stored = sp_vec_new();
	}

	if (sp_streq(action, "ingest")) {
		if (sp_streq(last, "--origin"))
			return starting(sp_strv_of("LICENSED_STANDARD", "PUBLIC", NULL), text);

		if (sp_streq(last, "--id") || sp_streq(last, "--revision"))
			return sp_strv_new();

		if (!args->len)
			return sp_strv_new();

		return starting(sp_strv_of("--id", "--revision", "--origin", "--retain-pdf",
					   "--allow-offload", "--candidate", "--layout", NULL),
				text);
	}

	for (size_t i = 0; i < SP_ARRAY_LEN(targeted_actions); i++)
		targeted = targeted || sp_streq(action, targeted_actions[i]);

	if (!targeted)
		return sp_strv_new();

	positional = sp_strv_new();

	for (size_t i = 0; i < args->len; i++) {
		if (!sp_startswith(args->items[i], "--"))
			sp_strv_push(positional, args->items[i]);
	}

	if (!positional->len) {
		for (size_t i = 0; i < stored->len; i++)
			sp_strv_push(values, SP_VEC_AT(struct standard_store_revision, stored,
						       i)->standard_id);

		if (sp_streq(action, "retrieval"))
			sp_strv_extend(values, modes);

		return starting(values, text);
	}

	if (positional->len == 1) {
		if (sp_streq(action, "retrieval") && sp_strv_contains(modes, positional->items[0]))
			return starting(sp_strv_of("--completion", NULL), text);

		for (size_t i = 0; i < stored->len; i++) {
			struct standard_store_revision *item = static_cast<struct standard_store_revision*>(stored->items[i]);

			if (sp_streq(item->standard_id, positional->items[0]))
				sp_strv_push(values, item->revision);
		}

		return starting(values, text);
	}

	if (sp_streq(action, "retrieval")) {
		if (sp_streq(last, "--completion"))
			return sp_strv_new();

		if (positional->len == 2)
			sp_strv_extend(values, modes);

		sp_strv_push(values, "--completion");

		return starting(values, text);
	}

	if (sp_streq(action, "rebuild"))
		return starting(sp_strv_of("--allow-offload", NULL), text);

	return sp_strv_new();
}

/**
 * @brief Names the document an action targets: the arguments, else the active binding.
 *
 * A binding that is merely unreadable is treated the same as none at all.
 *
 * @param op           The operator.
 * @param args         The action's arguments; the first two are used when given.
 * @param standard_id  Receives the identifier.
 * @param revision     Receives the revision.
 * @return 0, or -1 with a pending error.
 * @exception StandardCommandError when nothing is named and nothing is bound.
 */

static int target(struct standard_operator *op, const struct sp_strv *args,
		  const char **standard_id, const char **revision)
{
	struct standard_binding *active;

	if (args->len) {
		*standard_id = args->items[0];
		*revision = args->items[1];

		return 0;
	}

	active = standard_operator_active_binding(op);

	if (!active && sp_err()) {
		if (!sp_err_is(&StandardCommandError))
			return -1;

		sp_err_clear();
	}

	if (!active)
		return SP_RAISE_INT(&StandardCommandError,
				    "no active standard; name the id and revision");

	*standard_id = active->standard_id;
	*revision = active->revision;

	return 0;
}

/**
 * @brief Extracts a candidate corpus beside the active one and reports it.
 *
 * @param op           The operator.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param pdf          PDF to re-extract.
 * @param layout       Also extract the layout artifact.
 * @return The report; NULL with a pending error.
 */

static char *render_candidate(struct standard_operator *op, const char *standard_id,
			      const char *revision, const char *pdf, bool layout)
{
	struct standard_ingest_ingest_candidate_opts opts = { .with_layout = layout };
	double started = sp_time_now();
	sp_val *diagnostics = NULL, *comparison;
	const char *candidate_id;
	double seconds;

	candidate_id = standard_ingest_ingest_candidate(op->store, pdf, standard_id, revision,
							&opts, &diagnostics);

	if (!candidate_id)
		return NULL;

	seconds = sp_time_now() - started;
	comparison = spv_get(diagnostics, "comparison");

	return sp_fmt("Extracted candidate %s for %s %s.\n"
		      "Active corpus:    %s\n"
		      "Candidate corpus: %s\n"
		      "Extractor: %s -> %s\n"
		      "Units: %s -> %s\n"
		      "Extraction seconds: %.2f\n"
		      "The candidate is isolated; the active corpus is unchanged.\n"
		      "Review with: /standard candidates %s %s",
		      candidate_id, standard_id, revision,
		      text_of(spv_get(diagnostics, "active_corpus_sha256")),
		      text_of(spv_get(diagnostics, "candidate_corpus_sha256")),
		      text_of(spv_get(diagnostics, "active_extractor_version")),
		      text_of(spv_get(diagnostics, "candidate_extractor_version")),
		      text_of(spv_get(spv_get(comparison, "old"), "unit_count")),
		      text_of(spv_get(spv_get(comparison, "candidate"), "unit_count")),
		      seconds, standard_id, revision);
}

/**
 * @brief Promotes every human-approved bitfield candidate, and only those.
 *
 * @param op           The operator.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @return The report; NULL with a pending error.
 * @exception StandardCommandError when the build is refused.
 */

static char *build_structure(struct standard_operator *op, const char *standard_id,
			     const char *revision)
{
	struct standard_commands_load_structure_set_result *set;
	struct standard_approval_store *approval_store;
	struct standard_semantic_set *semantics;
	struct standard_semantic_manifest *semantic_manifest;
	struct sp_map *approvals = NULL;
	struct sp_vec *units;
	struct sp_set *source_ids;
	struct sp_strv *lines, *reasons_sorted;
	sp_val *refused = NULL, *reasons;
	const char *layout_fingerprint, *corpus;
	int64_t approved = 0;

	set = standard_commands_load_structure_set(op->store, standard_id, revision);

	if (!set)
		goto failed;

	approval_store = standard_approval_store_new(op->store);

	if (standard_approval_store_load(approval_store, standard_id, revision, &approvals,
					 &refused) < 0)
		goto failed;

	if (!spv_has(set->layout, "layout_fingerprint"))
		return static_cast<char*>(sp_raise(&KeyError, "'layout_fingerprint'"));

	layout_fingerprint = text_of(spv_get(set->layout, "layout_fingerprint"));
	corpus = set->corpus->corpus_manifest_sha256;
	units = standard_store_load_units(op->store, standard_id, revision);

	if (!units)
		goto failed;

	semantics = standard_semantic_build_semantics(
		set->structures, approvals, standard_id, revision, corpus, layout_fingerprint,
		set->manifest->structure_fingerprint, set->layout, units);

	if (!semantics)
		goto failed;

	/*
	 * Validation re-checks the built semantics against the very corpus,
	 * layout and geometry fingerprints they claim to have been built from.
	 */

	source_ids = sp_set_new();

	for (size_t i = 0; i < units->len; i++)
		sp_set_add(source_ids, SP_VEC_AT(struct standard_document_unit, units,
						 i)->source_id);

	if (standard_semantic_validate_semantics(semantics, set->structures, source_ids, corpus,
						 layout_fingerprint,
						 set->manifest->structure_fingerprint) < 0)
		goto failed;

	for (size_t i = 0; approvals && i < approvals->len; i++) {
		if (standard_bitfield_approval_approves(static_cast<const struct standard_bitfield_approval*>(approvals->entries[i].value)))
			approved++;
	}

	semantic_manifest = standard_semantic_store_build_semantic_manifest(
		semantics, standard_id, revision, corpus, layout_fingerprint,
		set->manifest->structure_fingerprint, approved, NULL);

	if (!semantic_manifest ||
	    !standard_semantic_store_save(standard_semantic_store_new(op->store),
					  semantic_manifest, semantics))
		goto failed;

	/*
	 * Blocked candidates are reported by reason: the operator needs to know
	 * what class of gate stopped them, not which ids.
	 */

	reasons = spv_dict();

	for (size_t i = 0; i < spv_len(semantics->blocked); i++) {
		const char *reason = text_of(spv_get(spv_at(semantics->blocked, (int64_t)i),
						    "reason"));

		spv_set_int(reasons, reason, spv_get_int(reasons, reason, 0) + 1);
	}

	lines = sp_strv_of(
		sp_fmt("Built semantic structure for %s %s.", standard_id, revision),
		sp_fmt("Bitfield candidates:    %zu", set->structures->bitfields->len),
		spv_len(refused) ? sp_fmt("Human approvals usable: %zu (%zu refused)",
					  sp_map_len(approvals), spv_len(refused))
				 : sp_fmt("Human approvals usable: %zu", sp_map_len(approvals)),
		sp_fmt("Bitfield definitions:   %lld",
		       (long long)semantic_manifest->bitfield_definition_count),
		sp_fmt("Field definitions:      %lld",
		       (long long)semantic_manifest->field_definition_count),
		sp_fmt("Packet definitions:     %lld",
		       (long long)semantic_manifest->packet_definition_count),
		sp_fmt("Blocked candidates:     %lld", (long long)semantic_manifest->blocked_count),
		NULL);
	reasons_sorted = sp_strv_sorted(spv_keys(reasons));

	for (size_t i = 0; i < reasons_sorted->len; i++)
		sp_strv_push(lines, sp_fmt("  %s: %lld", reasons_sorted->items[i],
					   (long long)spv_get_int(reasons, reasons_sorted->items[i],
								  0)));

	sp_strv_push(lines, sp_fmt("Semantic fingerprint: %s",
				   semantic_manifest->semantic_fingerprint));

	return sp_join("\n", lines);

failed:
	if (sp_err_is(&StandardSemanticError) || sp_err_is(&StandardStoreError) ||
	    sp_err_is(&FileNotFoundError))
		return static_cast<char*>(wrap_error("structure build refused: "));

	return NULL;
}

/**
 * @brief Records an operator's approval, but only behind every review gate.
 *
 * @param op           The operator.
 * @param standard_id  Standard identifier.
 * @param revision     Revision label.
 * @param reviewer     Who approves; NULL for the session's operator.
 * @return The report; NULL with a pending error.
 * @exception StandardCommandError when the review is unusable, incomplete or
 *            blocks approval.
 */

static char *approve(struct standard_operator *op, const char *standard_id,
		     const char *revision, const char *reviewer)
{
	struct standard_review *review;
	struct standard_ingestion_manifest *manifest, *updated;
	sp_val *summary, *blocking, *evidence;
	const char *reviewed_at;

	/* Loading verifies the corpus and refuses a review of another generation. */

	review = standard_review_load(op->store, standard_id, revision, NULL, reviewer);

	if (!review) {
		if (sp_err_is(&StandardReviewError) || sp_err_is(&StandardStoreError) ||
		    sp_err_is(&FileNotFoundError))
			return static_cast<char*>(wrap_error("approval refused: "));

		return NULL;
	}

	summary = standard_review_summary(review);

	if (!standard_review_is_complete(review))
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"approval refused: %lld of %lld review rows are not human-reviewed",
				(long long)spv_get_int(summary, "UNREVIEWED", 0),
				(long long)spv_get_int(summary, "TOTAL", 0)));

	blocking = standard_review_blocking(review);

	if (spv_len(blocking)) {
		struct sp_strv *detail = sp_strv_new();
		const char *key;
		sp_val *value;

		SPV_DICT_FOREACH(blocking, key, value)
			sp_strv_push(detail, sp_fmt("%s=%lld", key,
						    (long long)spv_as_int(value, 0)));

		return static_cast<char*>(sp_raise(&StandardCommandError,
				"approval refused: review findings block approval (%s)",
				sp_join(", ", detail)));
	}

	manifest = standard_store_load_manifest(op->store, standard_id, revision);

	if (!manifest)
		return NULL;

	reviewed_at = now();

	/*
	 * The recorded evidence names the review file and its schema, so a
	 * later reader can tell which gate actually ran.
	 */

	evidence = spv_dict_of("review_file", spv_str(sp_path_name(review->path)),
			       "review_schema_version",
			       spv_int(STANDARD_REVIEW_REVIEW_SCHEMA_VERSION),
			       "rows_reviewed", spv_int(spv_get_int(summary, "TOTAL", 0)),
			       "summary", summary, NULL);
	updated = standard_store_record_human_validation(op->store, standard_id, revision,
							 HUMAN_VALIDATION_STATUS_APPROVED,
							 review->reviewer, reviewed_at, evidence);

	if (!updated)
		return NULL;

	return sp_fmt("Approved %s revision %s.\n"
		      "Corpus: %s\n"
		      "Extractor: %s\n"
		      "Validation: %s -> %s\n"
		      "Reviewer: %s at %s\n"
		      "Rows reviewed: %lld (PASS %lld, ACCEPTABLE_WARNING %lld)",
		      standard_id, revision, updated->corpus_manifest_sha256,
		      updated->extractor_version,
		      human_validation_status_str(manifest->human_validation_status),
		      human_validation_status_str(updated->human_validation_status),
		      review->reviewer, reviewed_at,
		      (long long)spv_get_int(summary, "TOTAL", 0),
		      (long long)spv_get_int(summary, "PASS", 0),
		      (long long)spv_get_int(summary, "ACCEPTABLE_WARNING", 0));
}

/**
 * @brief Gives the vector index's fingerprint, or why there is none.
 *
 * @param vector  Manifest built; NULL when none.
 * @param error   Why none was built; NULL when none is configured.
 * @return The text a report shows.
 */

static const char *vector_outcome(const struct standard_vector_index_manifest *vector,
				  const char *error)
{
	if (vector)
		return vector->vector_index_fingerprint;

	return or_str(error, "not configured");
}

/**
 * @brief Carries out `/standard list`.
 *
 * Every stored document with the parameters it was ingested with: looking
 * must not require binding, which every session on the machine shares.
 *
 * @param op  The operator.
 * @return The listing; NULL with a pending error.
 */

static char *action_list(struct standard_operator *op)
{
	struct sp_vec *values = standard_store_list_standards(op->store);
	struct standard_binding *bound;
	struct sp_vec *companions;
	struct sp_set *companion_keys = sp_set_new();
	struct sp_strv *lines;

	if (!values)
		return NULL;

	if (!values->len)
		return sp_strdup("No standards ingested.");

	bound = standard_operator_active_binding(op);

	if (!bound && sp_err()) {
		if (!sp_err_is(&Exception))
			return NULL;

		sp_err_clear();
	}

	companions = standard_operator_companion_bindings(op);

	if (!companions) {
		if (!sp_err_is(&Exception))
			return NULL;

		sp_err_clear();
		companions = sp_vec_new();
	}

	for (size_t i = 0; i < companions->len; i++) {
		struct standard_binding *item = static_cast<struct standard_binding*>(companions->items[i]);

		sp_set_add(companion_keys, sp_fmt("%s\n%s", item->standard_id, item->revision));
	}

	lines = sp_strv_of("Available standards:", NULL);

	for (size_t i = 0; i < values->len; i++) {
		struct standard_store_revision *value = static_cast<struct standard_store_revision*>(values->items[i]);
		struct standard_ingestion_manifest *manifest;
		const char *mark = "";

		if (bound && sp_streq(bound->standard_id, value->standard_id) &&
		    sp_streq(bound->revision, value->revision))
			mark = "  <- bound";
		else if (sp_set_has(companion_keys,
				    sp_fmt("%s\n%s", value->standard_id, value->revision)))
			mark = "  <- companion";

		sp_strv_push(lines, sp_fmt("\n  %s %s%s", value->standard_id, value->revision,
					   mark));

		/*
		 * A manifest that cannot be read is reported rather than skipped:
		 * a document whose parameters are unknown is what a reader most
		 * needs to be told about.
		 */

		manifest = standard_store_load_manifest(op->store, value->standard_id,
							value->revision);

		if (!manifest) {
			if (!sp_err_is(&Exception))
				return NULL;

			sp_strv_push(lines, sp_fmt("    manifest unreadable (%s)",
						   sp_err_type()->name));
			sp_err_clear();
			continue;
		}

		sp_strv_push(lines, sp_fmt("    origin      %s  ·  %s", manifest->source_origin,
					   manifest->raw_pdf_retained
						   ? "the document itself is retained"
						   : "extraction only"));
		sp_strv_push(lines, sp_fmt("    extractor   %s", manifest->extractor_version));
		sp_strv_push(lines, sp_fmt("    corpus      %lld units  ·  %lld requirements  ·  "
					   "%lld recommendations  ·  %lld pages",
					   (long long)manifest->canonical_unit_count,
					   (long long)manifest->requirement_count,
					   (long long)manifest->recommendation_count,
					   (long long)manifest->page_count));
		sp_strv_push(lines, sp_fmt("    validation  %s", human_validation_status_str(
						   manifest->human_validation_status)));

		if (manifest->extraction_errors && manifest->extraction_errors->len)
			sp_strv_push(lines, sp_fmt("    errors      %zu at extraction",
						   manifest->extraction_errors->len));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Carries out `/standard status`.
 *
 * A binding the store can no longer honour is reported, not raised: status
 * is the command an operator runs precisely to diagnose that.
 *
 * @param op  The operator.
 * @return The status; NULL with a pending error.
 */

static char *action_status(struct standard_operator *op)
{
	struct standard_binding *binding = standard_operator_active_binding(op);
	struct standard_ingestion_manifest *manifest;
	struct standard_vector_index_manifest *vector = NULL;
	struct standard_cross_reference_index_manifest *crossrefs = NULL;
	struct sp_vec *companions;
	struct sp_strv *lines, *disclosure_lines;
	sp_val *disclosures;
	const char *vector_status, *crossref_status, *state, *summary, *candidates;

	if (!binding) {
		if (sp_err_is(&StandardCommandError)) {
			const char *reason = sp_err_msg();

			sp_err_clear();

			return standard_operator_stale_binding_status(op, reason);
		}

		if (sp_err())
			return NULL;

		return sp_strdup("Active standard: none");
	}

	manifest = standard_store_load_manifest(op->store, binding->standard_id,
						binding->revision);

	if (!manifest)
		return NULL;

	/*
	 * Vector search and cross references are optional companions to the
	 * lexical index; each reports its own absence. A missing vector index
	 * is the normal state when no embedding model is configured.
	 */

	if (standard_store_load_vector_index(op->store, binding->standard_id, binding->revision,
					     false, &vector, NULL) == 0) {
		vector_status = sp_fmt("Vector: READY\nmodel: %s\nmodel revision: %s",
				       vector->embedding_model_id,
				       vector->embedding_model_revision);
	} else if (sp_err_is(&FileNotFoundError)) {
		/* Mirrors the embedder configuration without building one. */

		const char *remote = sp_strip(sp_env_get("SPEAR_STANDARD_EMBED_REMOTE", ""));
		bool local_cpu = sp_streq(sp_env_get("SPEAR_STANDARD_EMBED_DEVICE", "cpu"), "cpu");

		sp_err_clear();

		if (sp_empty(sp_env_get("SPEAR_STANDARD_EMBED_MODEL", NULL)))
			vector_status = "Vector: NOT CONFIGURED (no embedding model, lexical "
					"retrieval)";
		else if (!local_cpu ||
			 (*remote && !sp_streq(manifest->source_origin,
					       STANDARD_VECTOR_INDEX_LICENSED_ORIGIN)))
			vector_status = "Vector: NOT BUILT (run /standard rebuild)";
		else if (*remote)
			vector_status = sp_fmt("Vector: NOT BUILT (licensed, kept off the local "
					       "CPU; /standard rebuild --allow-offload would "
					       "send its text to %s)", remote);
		else
			vector_status = "Vector: NOT BUILT (no remote embedder, and the local CPU "
					"is not used for a corpus)";
	} else if (sp_err_is(&Exception)) {
		vector_status = sp_fmt("Vector: UNAVAILABLE (%s)", sp_err_type()->name);
		sp_err_clear();
	} else {
		return NULL;
	}

	if (standard_store_load_cross_reference_index(op->store, binding->standard_id,
						      binding->revision, false, &crossrefs,
						      NULL) == 0) {
		crossref_status = sp_fmt("Cross references: READY\nresolved: %lld\n"
					 "ambiguous: %lld\nunresolved: %lld",
					 (long long)crossrefs->resolved_count,
					 (long long)crossrefs->ambiguous_count,
					 (long long)crossrefs->unresolved_count);
	} else if (sp_err_is(&Exception)) {
		crossref_status = sp_fmt("Cross references: UNAVAILABLE (%s)", sp_err_type()->name);
		sp_err_clear();
	} else {
		return NULL;
	}

	/*
	 * Whether this licensed text was ever sent off this machine has one
	 * answer, and it belongs on the status line.
	 */

	disclosures = standard_vector_index_offload_disclosures(op->store, binding->standard_id,
								binding->revision);

	if (!disclosures)
		return NULL;

	disclosure_lines = sp_strv_of(sp_fmt("Origin: %s", manifest->source_origin), NULL);

	for (size_t i = 0; i < spv_len(disclosures); i++) {
		sp_val *item = spv_at(disclosures, (int64_t)i);

		sp_strv_push(disclosure_lines,
			     sp_fmt("⚠ text sent off this machine: %s on %s (%s units, %s, "
				    "operator override)",
				    text_of(spv_get(item, "target")), text_of(spv_get(item, "at")),
				    text_of(spv_get(item, "unit_count")),
				    text_of(spv_get(item, "model_id"))));
	}

	state = standard_store_index_state(op->store, binding->standard_id, binding->revision);

	if (!state)
		return NULL;

	summary = standard_commands_retrieval_summary(op->store, binding->standard_id,
						      binding->revision);

	if (!summary)
		return NULL;

	candidates = standard_operator_candidate_summary(op, binding->standard_id,
							 binding->revision);

	if (!candidates)
		return NULL;

	companions = standard_operator_companion_bindings(op);

	if (!companions)
		return NULL;

	lines = sp_strv_of(
		sp_fmt("Active: %s", binding->standard_id),
		sp_fmt("Revision: %s", binding->revision),
		sp_fmt("PDF SHA: %s", binding->pdf_sha256),
		sp_fmt("Active corpus: %s", binding->corpus_manifest_sha256),
		sp_fmt("Extractor: %s", binding->extractor_version),
		sp_join("\n", disclosure_lines),
		sp_fmt("Retrieval indexes: %s", state),
		sp_fmt("Lexical index: %s", text_or_none(binding->index_fingerprint)),
		vector_status, crossref_status,
		sp_fmt("Retrieval fingerprint: %s", text_or_none(binding->retrieval_fingerprint)),
		sp_fmt("Retrieval: %s", summary),
		sp_fmt("Validation: %s",
		       human_validation_status_str(manifest->human_validation_status)),
		candidates, NULL);

	for (size_t i = 0; i < companions->len; i++) {
		struct standard_binding *item = static_cast<struct standard_binding*>(companions->items[i]);

		sp_strv_push(lines, sp_fmt("Companion: %s %s", item->standard_id, item->revision));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Carries out `/standard rebuild`.
 *
 * @param op    The operator.
 * @param args  The action's arguments.
 * @return The report; NULL with a pending error.
 */

static char *action_rebuild(struct standard_operator *op, const struct sp_strv *args)
{
	const char *usage = "usage: /standard rebuild [<id> <revision>] [--allow-offload]";
	struct sp_strv *rest = sp_strv_new();
	const char *standard_id, *revision, *vector_error;
	struct standard_index_manifest *index;
	struct standard_cross_reference_index_manifest *crossrefs;
	struct standard_vector_index_manifest *vector;
	struct standard_binding *active;
	bool allow_offload = sp_strv_contains(args, "--allow-offload");

	for (size_t i = 0; i < args->len; i++) {
		if (!sp_streq(args->items[i], "--allow-offload"))
			sp_strv_push(rest, args->items[i]);
	}

	if (rest->len != 0 && rest->len != 2)
		return static_cast<char*>(sp_raise(&StandardCommandError, "%s", usage));

	if (rest->len) {
		standard_id = rest->items[0];
		revision = rest->items[1];
	} else {
		active = standard_operator_active_binding(op);

		if (!active) {
			if (sp_err())
				return NULL;

			return static_cast<char*>(sp_raise(&StandardCommandError, "no active standard to rebuild"));
		}

		standard_id = active->standard_id;
		revision = active->revision;
	}

	index = standard_retrieval_rebuild_lexical_index(
		op->store, standard_id, revision,
		SP_TEMP(struct standard_retrieval_rebuild_lexical_index_opts, {
			.progress = op->progress, .progress_ctx = op->progress_ctx }));

	if (!index)
		return NULL;

	crossrefs = standard_crossrefs_rebuild_cross_reference_index(
		op->store, standard_id, revision,
		SP_TEMP(struct standard_crossrefs_rebuild_cross_reference_index_opts, {
			.progress = op->progress, .progress_ctx = op->progress_ctx }));

	if (!crossrefs)
		return NULL;

	/* The vector index degrades retrieval when absent; it never fails a rebuild. */

	vector = build_vector_index(op, standard_id, revision, allow_offload, &vector_error);

	if (!vector && sp_err())
		return NULL;

	/*
	 * Rebinding refreshes the retrieval fingerprint the new indexes carry,
	 * but only for the revision that is actually bound right now.
	 */

	active = standard_operator_active_binding(op);

	if (!active && sp_err())
		return NULL;

	if (active && sp_streq(active->standard_id, standard_id) &&
	    sp_streq(active->revision, revision) &&
	    !standard_operator_use(op, standard_id, revision))
		return NULL;

	return sp_fmt("Rebuilt lexical index %s; cross references %s; vector %s.",
		      index->index_fingerprint, crossrefs->cross_reference_index_fingerprint,
		      vector_outcome(vector, vector_error));
}

/**
 * @brief Carries out `/standard retrieval`: shows, or records, how a document is searched.
 *
 * @param op    The operator.
 * @param args  The action's arguments.
 * @return The summary; NULL with a pending error.
 */

static char *action_retrieval(struct standard_operator *op, const struct sp_strv *args)
{
	const char *usage = "usage: /standard retrieval [<id> <revision>] [lexical|vector|hybrid] "
			    "[--completion <n>]";
	struct sp_strv *rest = sp_strv_copy(args);
	const char *standard_id, *revision, *mode = NULL;
	bool has_completion = false;
	int64_t completion = 0;
	ssize_t at = sp_strv_index(rest, "--completion");
	char *summary;

	if (at >= 0) {
		if ((size_t)at + 1 >= rest->len ||
		    !sp_parse_int(rest->items[at + 1], &completion) || completion < 0)
			return static_cast<char*>(sp_raise(&StandardCommandError, "%s", usage));

		has_completion = true;
		sp_strv_pop(rest, at);
		sp_strv_pop(rest, at);
	}

	if (rest->len == 1 || rest->len == 3) {
		mode = sp_lower(rest->items[rest->len - 1]);
		sp_strv_pop(rest, -1);

		if (!sp_strv_contains(standard_store_retrieval_modes(), mode))
			return static_cast<char*>(sp_raise(&StandardCommandError, "%s", usage));
	}

	if (rest->len == 2) {
		standard_id = rest->items[0];
		revision = rest->items[1];
	} else if (!rest->len) {
		struct standard_binding *active = standard_operator_active_binding(op);

		if (!active) {
			if (sp_err())
				return NULL;

			return static_cast<char*>(sp_raise(&StandardCommandError, "no active standard; name one: %s",
					usage));
		}

		standard_id = active->standard_id;
		revision = active->revision;
	} else {
		return static_cast<char*>(sp_raise(&StandardCommandError, "%s", usage));
	}

	if (mode || has_completion) {
		sp_val *current = standard_store_load_retrieval_settings(op->store, standard_id,
									 revision);
		const char *saved_mode = mode;
		int64_t saved_completion = completion;

		if (!current) {
			if (!sp_err_is(&StandardStoreError))
				return NULL;

			sp_err_clear();
			current = spv_dict();
		}

		if (!saved_mode)
			saved_mode = spv_has(current, "mode") ? text_of(spv_get(current, "mode"))
							      : "hybrid";

		if (!has_completion)
			saved_completion = spv_get_int(current, "evidence_completion", 0);

		if (standard_store_save_retrieval_settings(op->store, standard_id, revision,
							   saved_mode, saved_completion) < 0) {
			if (sp_err_is(&FileNotFoundError) || sp_err_is(&StandardStoreError))
				return static_cast<char*>(wrap_error(""));

			return NULL;
		}
	}

	summary = standard_commands_retrieval_summary(op->store, standard_id, revision);

	if (!summary)
		return NULL;

	return sp_fmt("Retrieval for %s %s: %s", standard_id, revision, summary);
}

/**
 * @brief Carries out `/standard ingest`.
 *
 * Nothing used to say a document was public, so the origin is optional and
 * only an explicit --origin may move a classification already recorded.
 *
 * @param op    The operator.
 * @param args  The action's arguments.
 * @return The report; NULL with a pending error.
 */

static char *action_ingest(struct standard_operator *op, const struct sp_strv *args)
{
	const char *pdf, *standard_id = NULL, *revision = NULL, *origin = NULL;
	const char *reclassified = NULL, *vector_error;
	bool retain = false, candidate = false, layout = false, allow_offload = false;
	struct standard_ingestion_manifest *manifest;
	struct standard_index_manifest *lexical;
	struct standard_cross_reference_index_manifest *crossrefs;
	struct standard_vector_index_manifest *vector;
	struct sp_strv *options;
	size_t index = 0;

	if (!args->len)
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"usage: /standard ingest <pdf> --id <id> --revision <revision> "
				"[--retain-pdf] [--origin LICENSED_STANDARD|PUBLIC]"));

	pdf = args->items[0];
	options = sp_strv_slice(args, 1, SP_END);

	while (index < options->len) {
		const char *option = options->items[index];

		if (sp_streq(option, "--retain-pdf")) {
			retain = true;
			index++;
		} else if (sp_streq(option, "--allow-offload")) {
			allow_offload = true;
			index++;
		} else if (sp_streq(option, "--candidate")) {
			candidate = true;
			index++;
		} else if (sp_streq(option, "--layout")) {
			layout = true;
			index++;
		} else if (sp_streq(option, "--origin") && index + 1 < options->len) {
			origin = sp_upper(sp_strip(options->items[index + 1]));

			if (!sp_streq(origin, "LICENSED_STANDARD") && !sp_streq(origin, "PUBLIC"))
				return static_cast<char*>(sp_raise(&StandardCommandError,
						"--origin must be LICENSED_STANDARD or PUBLIC"));

			index += 2;
		} else if ((sp_streq(option, "--id") || sp_streq(option, "--revision")) &&
			   index + 1 < options->len) {
			if (sp_streq(option, "--id"))
				standard_id = options->items[index + 1];
			else
				revision = options->items[index + 1];

			index += 2;
		} else {
			return static_cast<char*>(sp_raise(&StandardCommandError,
					"unknown or incomplete ingestion option: %s", option));
		}
	}

	if (sp_empty(standard_id) || sp_empty(revision))
		return static_cast<char*>(sp_raise(&StandardCommandError, "ingestion requires --id and --revision"));

	/*
	 * A candidate is extracted beside the active corpus and never replaces
	 * it, so the options that act on the active corpus are refused.
	 */

	if (candidate) {
		if (retain)
			return static_cast<char*>(sp_raise(&StandardCommandError,
					"--retain-pdf applies to the active corpus, not a "
					"candidate"));

		return render_candidate(op, standard_id, revision, pdf, layout);
	}

	if (layout)
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"--layout is only available for --candidate"));

	manifest = standard_ingest_ingest_pdf(
		op->store, pdf, standard_id, revision,
		SP_TEMP(struct standard_ingest_ingest_pdf_opts, {
			.retain_pdf = retain,
			.source_origin = or_str(origin, "LICENSED_STANDARD"),
			.progress = op->progress, .progress_ctx = op->progress_ctx }));

	if (!manifest)
		return NULL;

	if (origin && !sp_streq(manifest->source_origin, origin)) {
		reclassified = standard_store_reclassify_origin(op->store, standard_id, revision,
								origin);

		if (!reclassified)
			return NULL;

		manifest = standard_store_load_manifest(op->store, standard_id, revision);

		if (!manifest)
			return NULL;
	}

	lexical = standard_retrieval_rebuild_lexical_index(
		op->store, standard_id, revision,
		SP_TEMP(struct standard_retrieval_rebuild_lexical_index_opts, {
			.progress = op->progress, .progress_ctx = op->progress_ctx }));

	if (!lexical)
		return NULL;

	crossrefs = standard_crossrefs_rebuild_cross_reference_index(
		op->store, standard_id, revision,
		SP_TEMP(struct standard_crossrefs_rebuild_cross_reference_index_opts, {
			.progress = op->progress, .progress_ctx = op->progress_ctx }));

	if (!crossrefs)
		return NULL;

	vector = build_vector_index(op, standard_id, revision, allow_offload, &vector_error);

	if (!vector && sp_err())
		return NULL;

	return sp_fmt("Ingested %s revision %s.\n"
		      "%s\n"
		      "Pages: %lld\nUnits: %lld\nSections: %lld\nWarnings: %zu\n"
		      "PDF SHA: %s\nCorpus SHA: %s\nLexical index: %s\nCross references: %s\n"
		      "Vector index: %s\nRaw PDF retained: %s",
		      standard_id, revision,
		      !sp_empty(reclassified)
			      ? sp_fmt("Reclassified: %s -> %s", reclassified,
				       manifest->source_origin)
			      : sp_fmt("Origin: %s", manifest->source_origin),
		      (long long)manifest->page_count, (long long)manifest->canonical_unit_count,
		      (long long)manifest->section_count,
		      manifest->warnings ? manifest->warnings->len : 0,
		      manifest->source_pdf_sha256, manifest->corpus_manifest_sha256,
		      lexical->index_fingerprint, crossrefs->cross_reference_index_fingerprint,
		      vector_outcome(vector, vector_error), retain ? "yes" : "no");
}

/**
 * @brief Carries out `/standard candidates`.
 *
 * @param op    The operator.
 * @param args  The action's arguments.
 * @return The report; NULL with a pending error.
 */

static char *action_candidates(struct standard_operator *op, const struct sp_strv *args)
{
	const char *standard_id, *revision;
	struct sp_strv *names, *lines;

	if (args->len != 0 && args->len != 2)
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"usage: /standard candidates [<id> <revision>]"));

	if (target(op, args, &standard_id, &revision) < 0)
		return NULL;

	names = standard_store_list_candidates(op->store, standard_id, revision);

	if (!names)
		return NULL;

	if (!names->len)
		return sp_fmt("No candidate corpora for %s %s.", standard_id, revision);

	lines = sp_strv_of(sp_fmt("Candidates for %s %s:", standard_id, revision), NULL);

	for (size_t i = 0; i < names->len; i++)
		sp_strv_push(lines, standard_operator_candidate_report(op, standard_id, revision,
								       names->items[i]));

	sp_strv_push(lines, "Promotion replaces the active corpus and requires operator review:");
	sp_strv_push(lines, sp_fmt("  /standard promote-candidate %s %s %s", standard_id,
				   revision, names->items[0]));

	return sp_join("\n", lines);
}

/**
 * @brief Carries out `/standard promote-candidate`.
 *
 * The promoted corpus invalidates every index the old binding named, so a
 * binding to it is dropped; a binding to another document is left alone,
 * since every session on the machine shares it.
 *
 * @param op    The operator.
 * @param args  The action's arguments.
 * @return The report; NULL with a pending error.
 */

static char *action_promote(struct standard_operator *op, const struct sp_strv *args)
{
	struct standard_ingestion_manifest *previous, *manifest = NULL;
	struct standard_binding *bound;
	const char *standard_id, *revision, *candidate_id;
	bool unbound;

	if (args->len != 3)
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"usage: /standard promote-candidate <id> <revision> "
				"<candidate-id>"));

	standard_id = args->items[0];
	revision = args->items[1];
	candidate_id = args->items[2];
	previous = standard_store_load_manifest(op->store, standard_id, revision);

	if (previous)
		manifest = standard_store_promote_candidate(op->store, standard_id, revision,
							    candidate_id);

	if (!manifest) {
		if (sp_err_is(&StandardStoreError) || sp_err_is(&FileNotFoundError))
			return static_cast<char*>(wrap_error("promotion refused: "));

		return NULL;
	}

	bound = standard_operator_active_binding(op);

	if (!bound && sp_err()) {
		/* Already failing closed. */

		if (!sp_err_is(&StandardCommandError))
			return NULL;

		sp_err_clear();
	}

	unbound = !bound || (sp_streq(bound->standard_id, standard_id) &&
			     sp_streq(bound->revision, revision));

	if (unbound && standard_operator_unbind(op) < 0)
		return NULL;

	return sp_fmt("Promoted %s for %s %s.\n"
		      "Previous corpus: %s\n"
		      "Active corpus:   %s\n"
		      "Extractor: %s -> %s\n"
		      "Units: %lld -> %lld\n"
		      "Previous generation retained as gen-%s.\n"
		      "Retrieval indexes: REBUILD_REQUIRED.\n"
		      "%s\n"
		      "Next: /standard rebuild %s %s then /standard use %s %s",
		      candidate_id, standard_id, revision, previous->corpus_manifest_sha256,
		      manifest->corpus_manifest_sha256, previous->extractor_version,
		      manifest->extractor_version, (long long)previous->canonical_unit_count,
		      (long long)manifest->canonical_unit_count,
		      sp_slice(previous->corpus_manifest_sha256, 0, 16),
		      unbound ? "Standard binding cleared; existing sessions fail closed."
			      : sp_fmt("Binding to %s %s left as it was.", bound->standard_id,
				       bound->revision),
		      standard_id, revision, standard_id, revision);
}

/**
 * @brief Carries out `/standard verify`: integrity in full, then the contents cross-check.
 *
 * @param op    The operator.
 * @param args  The action's arguments.
 * @return The report; NULL with a pending error.
 */

static char *action_verify(struct standard_operator *op, const struct sp_strv *args)
{
	const char *standard_id, *revision, *key;
	struct sp_strv *lines;
	struct sp_vec *units;
	sp_val *integrity, *report, *value, *rate, *missing, *disagreements;
	char *agreement;

	if (args->len != 0 && args->len != 2)
		return static_cast<char*>(sp_raise(&StandardCommandError, "usage: /standard verify [<id> <revision>]"));

	if (target(op, args, &standard_id, &revision) < 0)
		return NULL;

	/* Everything checked in full: this is the command that exists to find out. */

	integrity = standard_store_verify_everything(op->store, standard_id, revision);

	if (!integrity)
		return NULL;

	lines = sp_strv_of(sp_fmt("Integrity of %s %s (checked in full):", standard_id,
				  revision), NULL);

	SPV_DICT_FOREACH(integrity, key, value)
		sp_strv_push(lines, sp_fmt("  %s: %s", sp_ljust(key, 10, ' '), text_of(value)));

	sp_strv_push(lines, "");
	units = standard_store_load_units(op->store, standard_id, revision);

	if (!units)
		return NULL;

	report = standard_ingest_verify_against_contents(units);
	rate = spv_get(report, "agreement_rate");
	missing = spv_get(report, "advertised_not_detected");
	agreement = sp_fmt("  page agreement                : %s/%s",
			   text_of(spv_get(report, "page_agreement")),
			   text_of(spv_get(report, "clauses_in_both")));

	if (rate)
		agreement = sp_fmt("%s (%.1f%%)", agreement, spv_as_float(rate, 0) * 100);

	sp_strv_push(lines, sp_fmt("Contents cross-check for %s %s:", standard_id, revision));
	sp_strv_push(lines, sp_fmt("  clauses in the contents table : %s",
				   text_of(spv_get(report, "contents_entries_with_a_page"))));
	sp_strv_push(lines, sp_fmt("  clause headings detected      : %s",
				   text_of(spv_get(report, "headings_detected"))));
	sp_strv_push(lines, sp_fmt("  comparable clauses            : %s",
				   text_of(spv_get(report, "clauses_in_both"))));
	sp_strv_push(lines, sp_fmt("  printed-page offset           : %s",
				   text_of(spv_get(report, "printed_page_offset"))));
	sp_strv_push(lines, agreement);
	sp_strv_push(lines, sp_fmt("  advertised but not detected   : %zu%s", spv_len(missing),
				   spv_truthy(missing) ? sp_fmt(" %s", spv_repr(missing)) : ""));
	disagreements = spv_get(report, "disagreements");

	for (size_t i = 0; i < spv_len(disagreements); i++) {
		sp_val *item = spv_at(disagreements, (int64_t)i);

		sp_strv_push(lines, sp_fmt("    clause %s: contents p%s (= p%s) but detected p%s "
					   "(%+lld)",
					   text_of(spv_get(item, "clause")),
					   text_of(spv_get(item, "contents_page")),
					   text_of(spv_get(item, "expected_page")),
					   text_of(spv_get(item, "detected_page")),
					   (long long)spv_as_int(spv_get(item, "delta"), 0)));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Carries out `/standard approve-bitfield`.
 *
 * The link options repeat, so they are consumed in order and whatever is
 * left over is the optional packet identity.
 *
 * @param op    The operator.
 * @param args  The action's arguments.
 * @return The report; NULL with a pending error.
 */

static char *action_approve_bitfield(struct standard_operator *op, const struct sp_strv *args)
{
	const char *usage = "usage: /standard approve-bitfield <id> <revision> <candidate-id> "
			    "<verdict> <role,role,...> [--accept-link <link-id>[=ROLE]] "
			    "[--decline-link <link-id>] [<packet-identity>]";
	struct sp_strv *accept = sp_strv_new(), *decline = sp_strv_new(), *rest = sp_strv_new();
	struct sp_strv *span_roles = sp_strv_new(), *pieces, *lines;
	struct sp_map *link_roles = sp_map_new();
	struct standard_bitfield_approval *approval;
	size_t i = 5;

	if (args->len < 5)
		return static_cast<char*>(sp_raise(&StandardCommandError, "%s", usage));

	while (i < args->len) {
		const char *token = args->items[i++];

		if (sp_streq(token, "--accept-link") || sp_streq(token, "--decline-link")) {
			char *value, *role;

			if (i >= args->len)
				return static_cast<char*>(sp_raise(&StandardCommandError, "%s needs a link id", token));

			/*
			 * "lnk-...=RESERVED" says what the linked field is; only FIELD
			 * and RESERVED are things a field can be.
			 */

			sp_partition(args->items[i++], "=", &value, &role);
			sp_strv_push(sp_streq(token, "--accept-link") ? accept : decline, value);

			if (*role)
				sp_map_set(link_roles, value, sp_upper(sp_strip(role)));
		} else {
			sp_strv_push(rest, token);
		}
	}

	if (rest->len > 1)
		return static_cast<char*>(sp_raise(&StandardCommandError, "%s", usage));

	pieces = sp_split(args->items[4], ",");

	for (size_t j = 0; j < pieces->len; j++) {
		if (*sp_strip(pieces->items[j]))
			sp_strv_push(span_roles, sp_strip(pieces->items[j]));
	}

	approval = standard_approval_store_approve(
		standard_approval_store_new(op->store), args->items[0], args->items[1],
		args->items[2], args->items[3], span_roles,
		SP_TEMP(struct standard_approval_store_approve_opts, {
			.packet_identity = rest->len ? rest->items[0] : NULL,
			.accept_links = accept, .decline_links = decline,
			.link_roles = link_roles }));

	if (!approval) {
		if (sp_err_is(&StandardSemanticError) || sp_err_is(&StandardStoreError))
			return static_cast<char*>(wrap_error("approval refused: "));

		return NULL;
	}

	lines = sp_strv_of(sp_fmt("Recorded %s for %s.", approval->verdict, approval->candidate_id),
			   !sp_empty(approval->supersedes) ? "Transition: REAPPROVAL"
							   : "Transition: INITIAL_APPROVAL",
			   sp_fmt("New event: %s", text_or_none(approval->event_id)), NULL);

	if (!sp_empty(approval->supersedes))
		sp_strv_push(lines, sp_fmt("Supersedes: %s", approval->supersedes));

	sp_strv_push(lines, sp_fmt("Reviewer: %s at %s", approval->reviewer,
				   approval->reviewed_at));
	sp_strv_push(lines, sp_fmt("Geometry: %s", approval->structure_fingerprint));
	sp_strv_push(lines, sp_fmt("Diagram field roles: %s", sp_join(", ", approval->span_roles)));

	for (size_t j = 0; approval->reviewed_links && j < approval->reviewed_links->len; j++) {
		struct standard_reviewed_link *item = static_cast<struct standard_reviewed_link*>(approval->reviewed_links->items[j]);

		sp_strv_push(lines, sp_fmt("Normative link %s: %s (bits %lld..%lld, word %s, "
					   "source %s)",
					   item->link_fingerprint,
					   item->accepted ? sp_fmt("ACCEPTED as %s", item->role)
							  : "DECLINED",
					   (long long)item->high_bit, (long long)item->low_bit,
					   text_of(item->word_index), item->normative_source_id));
	}

	sp_strv_push(lines, sp_fmt("Review evidence: %s",
				   text_or_none(approval->review_evidence_fingerprint)));
	sp_strv_push(lines, sp_fmt("Packet identity: %s",
				   or_str(approval->packet_identity, "none")));

	return sp_join("\n", lines);
}

/**
 * @brief Tells whether a pending error is one an approval-history action refuses with.
 *
 * @return true for the history, semantic, store and missing-file errors.
 */

static bool history_refusal(void)
{
	return sp_err_is(&StandardApprovalHistoryError) || sp_err_is(&StandardSemanticError) ||
	       sp_err_is(&StandardStoreError) || sp_err_is(&FileNotFoundError);
}

/**
 * @brief Carries out `/standard approval-history`.
 *
 * @param op    The operator.
 * @param args  The action's arguments.
 * @return The report; NULL with a pending error.
 */

static char *action_approval_history(struct standard_operator *op, const struct sp_strv *args)
{
	struct standard_approval_history *history;
	struct sp_vec *events;
	struct sp_map *approvals = NULL;
	struct sp_set *active = sp_set_new();
	struct sp_strv *lines, *keys, *carried = sp_strv_new();
	enum evidence_status status;
	const char *standard_id, *revision, *candidate_id, *for_target;
	sp_val *problems = NULL;

	if (args->len != 2 && args->len != 3)
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"usage: /standard approval-history <id> <revision> "
				"[<candidate-id>]"));

	standard_id = args->items[0];
	revision = args->items[1];
	candidate_id = args->len == 3 ? args->items[2] : NULL;
	history = standard_approval_history_new(op->store);
	events = standard_approval_history_events(history, standard_id, revision, candidate_id);

	if (events && standard_approval_store_load(standard_approval_store_new(op->store),
						   standard_id, revision, &approvals, NULL) == 0)
		problems = standard_approval_history_verify(history, standard_id, revision,
							    approvals);

	if (!problems) {
		if (history_refusal())
			return static_cast<char*>(wrap_error("approval history refused: "));

		return NULL;
	}

	for (size_t i = 0; approvals && i < approvals->len; i++) {
		struct standard_bitfield_approval *item = static_cast<struct standard_bitfield_approval*>(approvals->entries[i].value);

		if (!sp_empty(item->event_id))
			sp_set_add(active, item->event_id);
	}

	for_target = candidate_id ? sp_fmt(" for %s", candidate_id) : "";

	/*
	 * No events at all is ambiguous on its own, so say whether the active
	 * approvals simply predate the log.
	 */

	if (!events->len)
		return sp_fmt("No recorded approval decisions%s in %s %s.\n"
			      "Active approvals: %zu; none names an event, so every one predates "
			      "the history log.", for_target, standard_id, revision,
			      sp_map_len(approvals));

	lines = sp_strv_of(sp_fmt("Approval history%s for %s %s:", for_target, standard_id,
				  revision), NULL);

	for (size_t i = 0; i < events->len; i++) {
		struct standard_approval_event *event = static_cast<struct standard_approval_event*>(events->items[i]);

		bool current = sp_set_has(active, event->event_id);

		sp_strv_push(lines, sp_fmt("  %s  %s%s", event->event_id,
					   approval_event_type_str(event->event_type),
					   current ? "  [ACTIVE]" : ""));
		sp_strv_push(lines, sp_fmt("    %s  %s  %zu role(s)  by %s at %s",
					   event->candidate_id, event->verdict,
					   event->span_roles ? event->span_roles->len : 0,
					   event->reviewer, event->approved_at));
		sp_strv_push(lines, sp_fmt("    geometry %s", event->structure_fingerprint));
		status = standard_approval_event_evidence_status(event);
		sp_strv_push(lines, sp_fmt("    evidence %s (%s)",
					   or_str(event->review_evidence_fingerprint, "-"),
					   evidence_status_str(status)));

		if (!sp_empty(event->supersedes))
			sp_strv_push(lines, sp_fmt("    supersedes %s", event->supersedes));
	}

	keys = sp_strv_sorted(sp_map_keys(approvals));

	for (size_t i = 0; i < keys->len; i++) {
		struct standard_bitfield_approval *item = static_cast<struct standard_bitfield_approval*>(sp_map_get(approvals, keys->items[i]));

		if (!item->event_id && (!candidate_id || sp_streq(keys->items[i], candidate_id)))
			sp_strv_push(carried, keys->items[i]);
	}

	if (carried->len)
		sp_strv_push(lines, sp_fmt("Active approvals predating the history log: %zu (%s)",
					   carried->len, sp_join(", ", carried)));

	if (!spv_len(problems)) {
		sp_strv_push(lines, "Consistency: OK");
	} else {
		struct sp_strv *found = sp_strv_new();

		for (size_t i = 0; i < spv_len(problems); i++) {
			sp_val *item = spv_at(problems, (int64_t)i);

			sp_strv_push(found, sp_fmt("%s: %s", text_of(spv_get(item, "candidate_id")),
						   text_of(spv_get(item, "reason"))));
		}

		sp_strv_push(lines, sp_fmt("Consistency: %s", sp_join("; ", found)));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Carries out `/standard migrate-approval-history`.
 *
 * Without --apply the migration only plans, so the same call is the dry run
 * the operator reads before committing to it.
 *
 * @param op    The operator.
 * @param args  The action's arguments.
 * @return The report; NULL with a pending error.
 */

static char *action_migrate(struct standard_operator *op, const struct sp_strv *args)
{
	struct standard_approval_store *approvals;
	struct standard_approval_history *history;
	struct sp_vec *before;
	struct sp_map *active = NULL;
	struct sp_strv *rest = sp_strv_new(), *lines;
	const char *standard_id, *revision;
	sp_val *planned = NULL;
	size_t legacy = 0, count;
	bool apply = false;

	for (size_t i = 0; i < args->len; i++) {
		const char *token = args->items[i];

		if (sp_streq(token, "--apply")) {
			apply = true;
			continue;
		}

		if (sp_startswith(token, "--"))
			return static_cast<char*>(sp_raise(&StandardCommandError,
					"unknown option %s for /standard migrate-approval-history",
					token));

		sp_strv_push(rest, token);
	}

	if (rest->len != 2)
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"usage: /standard migrate-approval-history <id> <revision> "
				"[--apply]"));

	standard_id = rest->items[0];
	revision = rest->items[1];
	approvals = standard_approval_store_new(op->store);
	history = standard_approval_history_new(op->store);
	before = standard_approval_history_events(history, standard_id, revision, NULL);

	if (before && standard_approval_store_load(approvals, standard_id, revision, &active,
						   NULL) == 0)
		planned = standard_approval_store_migrate_history(approvals, standard_id, revision,
								  !apply);

	if (!planned) {
		if (history_refusal())
			return static_cast<char*>(wrap_error("migration refused: "));

		return NULL;
	}

	count = spv_len(planned);

	for (size_t i = 0; i < count; i++) {
		if (!spv_get(spv_at(planned, (int64_t)i), "review_evidence_fingerprint"))
			legacy++;
	}

	if (apply) {
		char *text = sp_fmt("Migrated approval history for %s %s.\n"
				    "Initial events created: %zu\n"
				    "Active approvals linked: %zu\n"
				    "Existing events preserved: %zu",
				    standard_id, revision, count, count, before->len);

		if (!count)
			text = sp_cat(text, "\nNothing to migrate; every approval was already "
				      "recorded.", NULL);

		return text;
	}

	lines = sp_strv_of(
		sp_fmt("Approval-history migration plan for %s %s:", standard_id, revision),
		sp_fmt("  Active approvals                     : %zu", sp_map_len(active)),
		sp_fmt("  Existing historical events           : %zu", before->len),
		sp_fmt("  Approvals requiring migration        : %zu", count),
		sp_fmt("  Events to create                     : %zu", count),
		sp_fmt("  Active pointers to attach            : %zu", count),
		sp_fmt("  Legacy approvals with no review evidence: %zu", legacy), NULL);

	for (size_t i = 0; i < count; i++) {
		sp_val *item = spv_at(planned, (int64_t)i);
		sp_val *evidence = spv_get(item, "review_evidence_fingerprint");

		sp_strv_push(lines, sp_fmt("  %s  %s  %s role(s)  by %s at %s",
					   text_of(spv_get(item, "candidate_id")),
					   text_of(spv_get(item, "verdict")),
					   text_of(spv_get(item, "roles")),
					   text_of(spv_get(item, "reviewer")),
					   text_of(spv_get(item, "approved_at"))));
		sp_strv_push(lines, sp_fmt("    evidence %s%s",
					   spv_truthy(evidence) ? text_of(evidence) : "<none>",
					   spv_truthy(evidence) ? ""
								: "  (predates evidence binding)"));
	}

	sp_strv_push(lines, count ? "Nothing was written. Re-run with --apply to record these."
				  : "Nothing to migrate; every approval is already recorded.");

	return sp_join("\n", lines);
}

/**
 * @brief Carries out one `/standard` command line.
 *
 * The line is split as a shell would split it. Ingest, rebuild and the
 * approval actions report their phases through the operator's progress
 * callback and may run for a long time.
 *
 * @param command  The whole line, starting with `/standard`.
 * @param op       Operator the command acts through.
 * @return The text to show the operator; NULL with a pending error on
 *         failure.
 * @exception StandardCommandError for a syntax error, an unknown action, bad
 *            arguments, or an action the store or a review gate refuses.
 * @exception StandardStoreError passed through from an action that reads the
 *            store without a refusal of its own (list, status, ingest,
 *            rebuild, verify).
 */

char *standard_commands_handle_standard_command(const char *command,
						struct standard_operator *op)
{
	struct sp_strv *parts = sp_shlex_split(command), *args;
	const char *action;
	struct standard_binding *binding;

	if (!parts) {
		if (sp_err_is(&ValueError))
			return static_cast<char*>(wrap_error("invalid /standard syntax: "));

		return NULL;
	}

	if (!parts->len || !sp_streq(parts->items[0], "/standard"))
		return static_cast<char*>(sp_raise(&StandardCommandError, "not a /standard command"));

	if (parts->len < 2)
		return static_cast<char*>(sp_raise(&StandardCommandError, "%s", standard_commands_standard_usage()));

	action = parts->items[1];
	args = sp_strv_slice(parts, 2, SP_END);

	if (sp_streq(action, "list")) {
		if (args->len)
			return static_cast<char*>(sp_raise(&StandardCommandError, "usage: /standard list"));

		return action_list(op);
	}

	if (sp_streq(action, "status")) {
		if (args->len)
			return static_cast<char*>(sp_raise(&StandardCommandError, "usage: /standard status"));

		return action_status(op);
	}

	if (sp_streq(action, "use")) {
		if (args->len != 2)
			return static_cast<char*>(sp_raise(&StandardCommandError,
					"usage: /standard use <id> <revision>"));

		binding = standard_operator_use(op, args->items[0], args->items[1]);

		if (!binding)
			return NULL;

		return sp_fmt("Bound %s revision %s.", binding->standard_id, binding->revision);
	}

	if (sp_streq(action, "unbind")) {
		if (args->len)
			return static_cast<char*>(sp_raise(&StandardCommandError, "usage: /standard unbind"));

		if (standard_operator_unbind(op) < 0)
			return NULL;

		return sp_strdup("Standard binding cleared.");
	}

	if (sp_streq(action, "add")) {
		if (args->len != 2)
			return static_cast<char*>(sp_raise(&StandardCommandError,
					"usage: /standard add <id> <revision>"));

		binding = standard_operator_add_companion(op, args->items[0], args->items[1]);

		if (!binding)
			return NULL;

		return sp_fmt("Bound %s revision %s beside the active standard.",
			      binding->standard_id, binding->revision);
	}

	if (sp_streq(action, "drop")) {
		if (args->len != 1)
			return static_cast<char*>(sp_raise(&StandardCommandError, "usage: /standard drop <id>"));

		if (!standard_operator_drop_companion(op, args->items[0])) {
			if (sp_err())
				return NULL;

			return static_cast<char*>(sp_raise(&StandardCommandError, "%s is not a companion standard",
					args->items[0]));
		}

		return sp_fmt("Dropped %s.", args->items[0]);
	}

	if (sp_streq(action, "rebuild"))
		return action_rebuild(op, args);

	if (sp_streq(action, "retrieval"))
		return action_retrieval(op, args);

	if (sp_streq(action, "ingest"))
		return action_ingest(op, args);

	if (sp_streq(action, "candidates"))
		return action_candidates(op, args);

	if (sp_streq(action, "promote-candidate"))
		return action_promote(op, args);

	if (sp_streq(action, "verify"))
		return action_verify(op, args);

	if (sp_streq(action, "approve-bitfield"))
		return action_approve_bitfield(op, args);

	if (sp_streq(action, "approval-history"))
		return action_approval_history(op, args);

	if (sp_streq(action, "migrate-approval-history"))
		return action_migrate(op, args);

	if (sp_streq(action, "build-structure")) {
		const char *standard_id, *revision;

		if (args->len != 0 && args->len != 2)
			return static_cast<char*>(sp_raise(&StandardCommandError,
					"usage: /standard build-structure [<id> <revision>]"));

		if (target(op, args, &standard_id, &revision) < 0)
			return NULL;

		return build_structure(op, standard_id, revision);
	}

	if (sp_streq(action, "approve")) {
		if (args->len != 2 && args->len != 3)
			return static_cast<char*>(sp_raise(&StandardCommandError,
					"usage: /standard approve <id> <revision> [<reviewer>]"));

		return approve(op, args->items[0], args->items[1],
			       args->len == 3 ? args->items[2] : NULL);
	}

	return static_cast<char*>(sp_raise(&StandardCommandError, "unknown /standard action: %s", action));
}

/**
 * @brief Re-derives the stored geometry and proves it is the one on disk.
 *
 * The structures are extracted again from the verified corpus and the pinned
 * layout; they must land on the fingerprint the store recorded.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return The manifest, the structures, the corpus manifest and the layout;
 *         NULL with a pending error on failure.
 * @exception StandardSemanticError when the stored geometry does not
 *            reproduce.
 * @exception StandardStructureError when the structures are missing or stale.
 * @exception StandardStoreError when the corpus does not verify.
 * @exception FileNotFoundError when the layout artifact is absent.
 */

struct standard_commands_load_structure_set_result *
standard_commands_load_structure_set(struct standard_store *store, const char *standard_id,
				     const char *revision)
{
	struct standard_commands_load_structure_set_result *result;
	struct standard_structure_manifest *manifest = NULL;
	struct standard_ingestion_manifest *corpus;
	struct standard_structure_set *structures;
	struct sp_vec *units;
	char *directory, *text, *fingerprint;
	sp_val *layout;

	if (standard_structure_store_load(standard_structure_store_new(store), standard_id,
					  revision, &manifest, NULL) < 0)
		return NULL;

	corpus = standard_store_verify_corpus(store, standard_id, revision, false);

	if (!corpus)
		return NULL;

	directory = standard_store_revision_dir(store, standard_id, revision, false);

	if (!directory)
		return NULL;

	text = sp_fs_read_text(sp_path_join(directory, "layout.json", NULL));

	if (!text)
		return NULL;

	layout = sp_json_loads(text);

	if (sp_err())
		return NULL;

	units = standard_store_load_units(store, standard_id, revision);

	if (!units)
		return NULL;

	structures = standard_structure_extract_structures(units, layout, standard_id, revision,
							   corpus->corpus_manifest_sha256);

	if (!structures)
		return NULL;

	/*
	 * Re-extraction must land on the fingerprint the store recorded;
	 * anything else means the geometry on disk no longer describes this
	 * corpus.
	 */

	fingerprint = standard_structure_structure_fingerprint(structures);

	if (!fingerprint)
		return NULL;

	if (!sp_streq(fingerprint, manifest->structure_fingerprint))
		return static_cast<struct standard_commands_load_structure_set_result*>(sp_raise(&StandardSemanticError,
				"the stored geometry does not reproduce; rebuild it before "
				"promoting"));

	result = SP_NEW(struct standard_commands_load_structure_set_result);
	result->manifest = manifest;
	result->structures = structures;
	result->corpus = corpus;
	result->layout = layout;

	return result;
}
