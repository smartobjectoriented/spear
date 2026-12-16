/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Strict operator-only `/standard` control plane.
 *
 * Ingestion, binding, rebuilds and human approvals; never a model tool.
 */

#include <client/standard/standard_commands.h>

#include <ctype.h>
#include <string.h>

#include <common/sp_fs.h>
#include <common/sp_shlex.h>
#include <common/sp_time.h>
#include <client/retrieval/embedding.h>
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
	return Datetime::now_iso(true, "seconds");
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

static bool same_source(const StandardBinding *a, const StandardBinding *b)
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

static const char *retrieval_identity(const StandardBinding *binding)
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

StandardOperator *StandardOperator::create(StandardStore *store)
{
	StandardOperator *self = SP_NEW(StandardOperator);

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

static sp_val *read_raw(StandardOperator *self)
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

static int write_document(StandardOperator *self, const sp_val *document)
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
 * @param companions  Vector of StandardBinding *; NULL keeps the
 *                    companions already recorded.
 * @return 0, or -1 with a pending error.
 */

static int write_active(StandardOperator *self, const StandardBinding *binding,
			const Vec *companions)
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
			spv_append(kept, (static_cast<const StandardBinding*>(companions->items[i]))->to_val());
	}

	document = spv_dict_of("schema_version", spv_int(1),
			       "active", binding->to_val(), NULL);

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

static int register_profile(StandardOperator *self,
			    const StandardBinding *binding)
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
 * @return The current binding; NULL when none is bound, and NULL with a
 *         pending error on failure (test sp_err()).
 * @exception StandardCommandError when the binding file is invalid or the
 *            canonical source changed.
 */

StandardBinding *StandardOperator::active_binding()
{
	StandardBinding *persisted, *current;
	char *text;
	sp_val *raw;

	if (!sp_fs_exists(this->active_path))
		return NULL;

	text = sp_fs_read_text(this->active_path);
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

	persisted = StandardBinding::from_val(spv_get(raw, "active"));

	if (!persisted)
		goto invalid;

	current = this->store->binding(persisted->standard_id, persisted->revision,
					 persisted->bound_at);

	if (!current)
		goto invalid;

	/*
	 * The binding names the exact bytes it was made against: silently
	 * rebinding would hide a source change.
	 */

	if (!same_source(persisted, current))
		return static_cast<StandardBinding*>(sp_raise(&StandardCommandError,
				"active standard canonical source changed; rebind refused"));

	/*
	 * Indexes may legitimately be rebuilt over an unchanged corpus, so a
	 * moved retrieval fingerprint is refreshed in place rather than refused.
	 */

	if (!sp_streq(retrieval_identity(persisted), retrieval_identity(current)) &&
	    write_active(this, current, NULL) < 0)
		return NULL;

	if (register_profile(this, current) < 0)
		return NULL;

	return current;

invalid:
	if (!sp_err_is(&Exception))
		return NULL;

	return static_cast<StandardBinding*>(wrap_error("active standard binding is invalid: "));
}

/**
 * @brief Binds one stored standard as the active one.
 *
 * Companions already bound are kept, except the one that becomes active.
 *
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return The new binding; NULL with a pending error on failure.
 * @exception StandardStoreError when the store cannot bind that revision.
 * @exception FileNotFoundError when the revision is not in the store.
 */

StandardBinding *StandardOperator::use(const char *standard_id, const char *revision)
{
	StandardBinding *binding = this->store->binding(standard_id,
								  revision, now());

	if (!binding || write_active(this, binding, NULL) < 0 ||
	    register_profile(this, binding) < 0)
		return NULL;

	this->selected_this_session = true;

	return binding;
}

/**
 * @brief Gives the standards bound beside the active one, each verified.
 *
 * A companion is read, searched and cited like the active standard and is
 * held to the same rule: a corpus that moved underneath it is refused.
 *
 * @return Vector of `StandardBinding *`, possibly empty; NULL with a
 *         pending error on failure.
 * @exception StandardCommandError when a companion binding is invalid or its
 *            canonical source changed.
 */

Vec *StandardOperator::companion_bindings()
{
	Vec *companions = Vec::create();
	sp_val *raw = read_raw(this), *recorded;

	if (!raw)
		return NULL;

	recorded = spv_get(raw, "companions");

	for (size_t i = 0; spv_is_list(recorded) && i < spv_len(recorded); i++) {
		StandardBinding *persisted, *current = NULL;

		persisted = StandardBinding::from_val(spv_at(recorded, (int64_t)i));

		if (persisted)
			current = this->store->binding(persisted->standard_id,
							 persisted->revision, persisted->bound_at);

		if (!current) {
			if (!sp_err_is(&Exception))
				return NULL;

			return static_cast<Vec*>(wrap_error("companion standard binding is invalid: "));
		}

		if (!same_source(persisted, current))
			return static_cast<Vec*>(sp_raise(&StandardCommandError,
					"companion standard %s canonical source changed; rebind "
					"refused", persisted->standard_id));

		if (register_profile(this, current) < 0)
			return NULL;

		companions->push(current);
	}

	return companions;
}

/**
 * @brief Binds one more standard beside the active one.
 *
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return The companion's binding; NULL with a pending error on failure.
 * @exception StandardCommandError when nothing is active, or when the
 *            standard named is the active one.
 * @exception StandardStoreError when the store cannot bind that revision.
 */

StandardBinding *StandardOperator::add_companion(const char *standard_id,
							 const char *revision)
{
	StandardBinding *active = this->active_binding();
	StandardBinding *binding;
	Vec *companions, *kept;

	if (!active) {
		if (sp_err())
			return NULL;

		return static_cast<StandardBinding*>(sp_raise(&StandardCommandError,
				"no active standard: bind one with /standard use first"));
	}

	if (sp_streq(standard_id, active->standard_id))
		return static_cast<StandardBinding*>(sp_raise(&StandardCommandError, "%s is already the active standard",
				standard_id));

	binding = this->store->binding(standard_id, revision, now());

	if (!binding)
		return NULL;

	companions = this->companion_bindings();

	if (!companions)
		return NULL;

	kept = Vec::create();

	for (size_t i = 0; i < companions->len; i++) {
		StandardBinding *item = static_cast<StandardBinding*>(companions->items[i]);

		if (!sp_streq(item->standard_id, standard_id))
			kept->push(item);
	}

	kept->push(binding);

	if (write_active(this, active, kept) < 0 || register_profile(this, binding) < 0)
		return NULL;

	this->selected_this_session = true;

	return binding;
}

/**
 * @brief Unbinds one companion standard.
 *
 * @param standard_id  Identifier of the companion.
 * @return true when it was bound and is no longer; false when nothing is
 *         active or it was not a companion, and false with a pending error
 *         on failure (test sp_err()).
 * @exception StandardCommandError when a binding is invalid.
 */

bool StandardOperator::drop_companion(const char *standard_id)
{
	StandardBinding *active = this->active_binding();
	Vec *companions, *kept;

	if (sp_err())
		return false;

	companions = this->companion_bindings();

	if (!companions)
		return false;

	kept = Vec::create();

	for (size_t i = 0; i < companions->len; i++) {
		StandardBinding *item = static_cast<StandardBinding*>(companions->items[i]);

		if (!sp_streq(item->standard_id, standard_id))
			kept->push(item);
	}

	if (!active || kept->len == companions->len)
		return false;

	return write_active(this, active, kept) == 0;
}

/**
 * @brief Gives the active binding as a session carries it.
 *
 * @return The binding as a dict, with a "companions" list when there are
 *         any; NULL when none is bound, and NULL with a pending error on
 *         failure (test sp_err()).
 * @exception StandardCommandError when a binding is invalid.
 */

sp_val *StandardOperator::session_binding()
{
	StandardBinding *active = this->active_binding();
	Vec *companions;
	sp_val *payload;

	if (!active)
		return NULL;

	payload = active->to_val();
	companions = this->companion_bindings();

	if (!companions)
		return NULL;

	if (companions->len) {
		sp_val *list = spv_list();

		for (size_t i = 0; i < companions->len; i++)
			spv_append(list, (static_cast<const StandardBinding*>(companions->items[i]))->to_val());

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
 * @param reason  Message of the StandardCommandError that refused the binding.
 * @return The status text, one fact per line. Never fails.
 */

char *StandardOperator::stale_binding_status(const char *reason)
{
	Strv *lines = Strv::of("Active standard: unavailable",
					   sp_fmt("Reason: %s", reason), NULL);
	StandardBinding *persisted = NULL;
	StandardIngestionManifest *current;
	const char *state;
	char *text;
	sp_val *raw = NULL;

	/*
	 * The binding file is already known to be unusable; if it cannot even
	 * be parsed there is nothing further to report.
	 */

	text = sp_fs_read_text(this->active_path);

	if (text)
		raw = sp_json_loads(text);

	if (spv_is_dict(raw) && spv_has(raw, "active"))
		persisted = StandardBinding::from_val(spv_get(raw, "active"));

	if (!persisted) {
		sp_err_clear();

		return sp_join("\n", lines);
	}

	lines->push(sp_fmt("Bound: %s %s", persisted->standard_id, persisted->revision));
	lines->push(sp_fmt("Bound corpus: %s", persisted->corpus_manifest_sha256));

	/*
	 * Whatever the store still holds for that revision is best-effort
	 * context for the operator, so a second failure stays silent.
	 */

	current = this->store->load_manifest(persisted->standard_id,
					       persisted->revision);

	if (current) {
		lines->push(sp_fmt("Active corpus: %s", current->corpus_manifest_sha256));
		lines->push(sp_fmt("Extractor: %s", current->extractor_version));
		state = this->store->index_state(persisted->standard_id,
						   persisted->revision);

		if (state) {
			lines->push(sp_fmt("Retrieval indexes: %s", state));
			lines->push(sp_fmt("Recover with: /standard rebuild %s %s then "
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
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return "Candidates: none" or the list of candidate identifiers; NULL with
 *         a pending error on failure.
 * @exception StandardStoreError when the revision cannot be listed.
 */

char *StandardOperator::candidate_summary(const char *standard_id, const char *revision)
{
	Strv *names = this->store->list_candidates(standard_id, revision);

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
 * @param standard_id   Identifier of the stored standard.
 * @param revision      Its revision.
 * @param candidate_id  Candidate to report.
 * @return The indented report.
 */

char *StandardOperator::candidate_report(const char *standard_id, const char *revision,
					 const char *candidate_id)
{
	StandardIngestionManifest *manifest = NULL;
	sp_val *diagnostics = NULL, *comparison, *old, *new_, *ids;
	Strv *lines;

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

	if (this->store->load_candidate(standard_id, revision, candidate_id,
					  &manifest, NULL) == 0)
		diagnostics = this->store->load_candidate_diagnostics(standard_id,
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
	lines = Strv::of(sp_fmt("  %s", candidate_id),
			   sp_fmt("    corpus: %s", manifest->corpus_manifest_sha256),
			   sp_fmt("    extractor: %s -> %s",
				  text_of(spv_get(diagnostics, "active_extractor_version")),
				  manifest->extractor_version), NULL);

	for (size_t i = 0; i < SP_ARRAY_LEN(pairs); i++)
		lines->push(sp_fmt("    %s: %s -> %s", pairs[i][0],
					   get_or_ask(old, pairs[i][1]),
					   get_or_ask(new_, pairs[i][1])));

	lines->push(sp_fmt("    source ids retained/removed/added: %s/%s/%s",
				   get_or_ask(ids, "retained"), get_or_ask(ids, "removed"),
				   get_or_ask(ids, "added")));
	lines->push(sp_fmt("    layout artifact: %s",
				   text_of(spv_get(diagnostics, "layout_artifact_present"))));
	lines->push("    review status: READY_FOR_OPERATOR_REVIEW");

	return sp_join("\n", lines);
}

/**
 * @brief Clears the binding: the file then records no active standard.
 *
 * @return 0, or -1 with a pending error.
 * @exception OSError when the binding file cannot be written.
 */

int StandardOperator::unbind()
{
	return write_document(this, spv_dict_of("schema_version", spv_int(1), "active", NULL,
						NULL));
}

/**
 * @brief Names the active standard and its companions, as recorded.
 *
 * Nothing is verified, so nothing slow runs: the binding file is read and
 * that is all.
 *
 * @return Vector of `struct standard_operator_bound_name *`, the active one
 *         first; NULL with a pending error on failure.
 * @exception OSError when the binding file exists and cannot be read.
 */

Vec *StandardOperator::bound_names()
{
	sp_val *raw = read_raw(this), *entries, *companions;
	Vec *names = Vec::create();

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
		names->push(name);
	}

	return names;
}

/** The embedding options ingest and rebuild take. */
#define EMBED_OPTIONS_USAGE \
	"[--offload [<host>]] [--local] [--embed-model <model>] [--embed-revision <revision>]"

/** What the embedding options mean, for the help of ingest and rebuild. */
#define EMBED_OPTIONS_HELP \
	"\n" \
	"Embedding (the vector index; without one, search is lexical):\n" \
	"  --offload [<host>]   embed on the GPU host: the one the corpora use\n" \
	"                       (active-embed-remote.conf, ~/.config/spear) unless\n" \
	"                       <host> names another. For a LICENSED_STANDARD this\n" \
	"                       is also your consent to send its text there; it is\n" \
	"                       recorded.\n" \
	"  --local              embed on this machine instead.\n" \
	"  --embed-model <m>    the model (default BAAI/bge-m3).\n" \
	"  --embed-revision <r> its revision (default: the one the local model\n" \
	"                       cache holds; the GPU host must resolve the same).\n" \
	"Without --offload or --local, the vector index is not built and the\n" \
	"report says why."

/** Every operator action, with the arguments it takes. */

static const struct standard_commands_action standard_actions[] = {
	{ "list", "", "the ingested documents and revisions",
	  "Lists every ingested document and revision, with the parameters it was\n"
	  "ingested with (origin, extractor, retrieval mode)." },
	{ "ingest", "<pdf> --id <id> --revision <revision> [--retain-pdf] "
		    "[--origin LICENSED_STANDARD|PUBLIC] [--licensed-to <licensee>] "
		    EMBED_OPTIONS_USAGE,
	  "extract a PDF and build its indexes",
	  "Extracts the PDF into canonical units (sections, requirements, tables),\n"
	  "then builds the lexical index, the cross references and, when asked, the\n"
	  "vector index. Ingesting a revision already in the store replaces its\n"
	  "corpus: to rebuild indexes only, use /standard rebuild.\n"
	  "\n"
	  "  --id <id>, --revision <revision>\n"
	  "                       how the document is named afterwards, e.g.\n"
	  "                       --id ANSI-VITA-49.2 --revision 2017-R2024.\n"
	  "  --origin <origin>    LICENSED_STANDARD (the default) or PUBLIC. A\n"
	  "                       licensed text leaves this machine only with\n"
	  "                       --offload, and stays out of images.\n"
	  "  --licensed-to <who>  who holds the licence, e.g. reds: a --profile reds\n"
	  "                       image then carries it, a public one never (see\n"
	  "                       /standard help license). Ingesting again keeps it.\n"
	  "  --retain-pdf         keep the original PDF in the store.\n"
	  EMBED_OPTIONS_HELP "\n"
	  "\n"
	  "Example:\n"
	  "  /standard ingest ~/vita492.pdf --id ANSI-VITA-49.2 --revision 2017-R2024 --offload" },
	{ "use", "<id> <revision>", "bind a document to the session",
	  "Binds the document: normative answers cite it, and only it, until\n"
	  "/standard unbind. Companions bound with /standard add are dropped." },
	{ "add", "<id> <revision>", "bind another document beside the active one",
	  "Binds a companion beside the active document, e.g. an architecture\n"
	  "manual beside the specification that refers to it. /standard drop removes it." },
	{ "drop", "<id>", "remove a companion",
	  "Removes the companion <id>; the active document stays bound." },
	{ "status", "", "what is bound, and the state of its indexes",
	  "Reports the bound document and its companions, the state of each index\n"
	  "(lexical, cross references, vector), and how it is searched." },
	{ "rebuild", "[<id> <revision>] " EMBED_OPTIONS_USAGE,
	  "rebuild the indexes without extracting again",
	  "Rebuilds the lexical index, the cross references and, when asked, the\n"
	  "vector index of a document (the bound one when none is named). The\n"
	  "corpus, its reviews and approvals are left as they are.\n"
	  EMBED_OPTIONS_HELP "\n"
	  "\n"
	  "Example:\n"
	  "  /standard rebuild ANSI-VITA-49.2 2017-R2024 --offload\n"
	  "  /standard retrieval ANSI-VITA-49.2 2017-R2024 hybrid" },
	{ "retrieval", "[<id> <revision>] [lexical|vector|hybrid] [--completion <n>]",
	  "show or set how a document is searched",
	  "Without a mode, shows how the document is searched. With one, records it\n"
	  "in the document: lexical (words), vector (meaning, needs the vector\n"
	  "index) or hybrid (both). --completion <n> sets how many neighbouring\n"
	  "units complete a piece of evidence." },
	{ "license", "<id> <revision> [<licensee>|--none]",
	  "show or record who holds a document's licence",
	  "A LICENSED_STANDARD stays out of every image but a private one. Naming\n"
	  "its licensee lets the image of that licensee carry it: licensed to reds,\n"
	  "a --profile reds image takes it, a --profile public image still never\n"
	  "does, and nor does the image of anyone else. The document stays\n"
	  "LICENSED_STANDARD: this says whose licence it is, not that its text is\n"
	  "free. The original PDF never travels with it.\n"
	  "\n"
	  "Without a licensee, shows the one recorded; --none forgets it.\n"
	  "\n"
	  "Example:\n"
	  "  /standard license ISO-26262 2018 reds" },
	{ "unbind", "", "bind nothing", "Clears the binding, companions included." },
	{ "verify", "[<id> <revision>]", "check a document in full",
	  "Rehashes every unit and recomputes every index fingerprint, then checks\n"
	  "the contents table; the bound document when none is named." },
	{ "candidates", "[<id> <revision>]", "alternative extractions of a document",
	  "Lists the candidate extractions held beside the promoted corpus." },
	{ "promote-candidate", "<id> <revision> <candidate-id>",
	  "make a candidate the corpus that answers",
	  "Replaces the corpus by the candidate <candidate-id> and rebuilds what\n"
	  "depends on it." },
	{ "approve", "<id> <revision> [<reviewer>]", "record human validation",
	  "Records that a person reviewed the extraction of the document." },
	{ "approve-bitfield", "<id> <revision> <candidate-id> <verdict> <role,role,...> "
			      "[--accept-link <link-id>[=ROLE]] [--decline-link <link-id>] "
			      "[<packet-identity>]",
	  "approve one candidate structure",
	  "Records a person's verdict on a candidate register map, with the role of\n"
	  "each field. spear-chat standard structure-review prints this command ready to\n"
	  "run." },
	{ "approval-history", "<id> <revision> [<candidate-id>]", "the recorded approvals",
	  "Shows the recorded approval decisions, and whether they agree with the\n"
	  "active approvals." },
	{ "migrate-approval-history", "<id> <revision> [--apply]",
	  "carry approvals over to the current format",
	  "Plans the migration of the approval history to the current format;\n"
	  "--apply carries it out." },
	{ "build-structure", "[<id> <revision>]", "build the structure registry",
	  "Builds the registry standard.get_structure reads from the approved\n"
	  "candidate structures, and only those." },
	{ NULL, NULL, NULL, NULL },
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
	Strv *names = Strv::create();

	for (const struct standard_commands_action *a = standard_actions; a->name; a++)
		names->push(a->name);

	return sp_fmt("usage: /standard %s", sp_join("|", names));
}

/**
 * @brief Gives the operator actions for the interactive help.
 *
 * @return One "  /standard <name> <arguments>" line per action, to print
 *         verbatim.
 */

Strv *standard_commands_standard_help_lines(void)
{
	Strv *lines = Strv::create();

	for (const struct standard_commands_action *a = standard_actions; a->name; a++) {
		if (*a->arguments)
			lines->push(sp_fmt("  /standard %s %s", a->name, a->arguments));
		else
			lines->push(sp_fmt("  /standard %s", a->name));
	}

	return lines;
}

/**
 * @brief Gives the help of `/standard`, or of one of its actions.
 *
 * @param name  The action; NULL for the list of every action.
 * @return The text; NULL with a pending error when no action has that name.
 * @exception StandardCommandError when no action has that name.
 */

char *standard_commands_standard_help(const char *name)
{
	Strv *lines = Strv::create();
	const struct standard_commands_action *a;

	if (!name) {
		lines->push(standard_commands_standard_usage());
		lines->push("");

		for (a = standard_actions; a->name; a++)
			lines->push(sp_fmt("  %-26s %s", a->name, a->summary));

		lines->push("");
		lines->push("'/standard help <action>' or '/standard <action> --help' describes one.");

		return sp_join("\n", lines);
	}

	for (a = standard_actions; a->name && !sp_streq(a->name, name); a++)
		;

	if (!a->name)
		return static_cast<char*>(sp_raise(&StandardCommandError, "no /standard action %s; %s",
						   name, standard_commands_standard_usage()));

	return sp_fmt("/standard %s%s%s\n\n%s", a->name, *a->arguments ? " " : "", a->arguments,
		      a->help);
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

char *standard_commands_retrieval_summary(StandardStore *store,
					  const char *standard_id, const char *revision)
{
	sp_val *declared = store->load_retrieval_settings(standard_id, revision);
	sp_val *mode_value, *recorded;
	const char *mode, *env_completion, *env_mode, *origin;
	Strv *overrides = Strv::create();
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
		overrides->push("SPEAR_STANDARD_RETRIEVAL_MODE");

	if (*env_completion)
		overrides->push("SPEAR_STANDARD_EVIDENCE_COMPLETION");

	if (overrides->len)
		origin = sp_fmt("overridden by %s", sp_join(", ", overrides));
	else if (spv_len(declared))
		origin = "set for this document";
	else
		origin = "default";

	return sp_fmt("%s, completion %lld (%s)", mode, (long long)completion, origin);
}

/** How a command embeds a standard, as its options say. */
struct embed_choice {
	struct standard_vector_index_embedder_opts opts; /**< Model, revision, host, consent. */
	bool offload;                                     /**< --offload: on the GPU host. */
	bool local;                                       /**< --local: on this machine. */
};

/**
 * @brief Reads one embedding option of a command.
 *
 * --offload embeds on the GPU host, the one the corpora use unless a host
 * follows; for a licensed standard it is also the consent to send its text
 * there (--allow-offload says the same). --local embeds on this machine.
 *
 * @param options  The command's options.
 * @param index    The option to read; moved past it and its value.
 * @param choice   Receives the choice.
 * @return 1 when the option was an embedding one, 0 when it was not, -1
 *         with a pending error when its value is missing.
 * @exception StandardCommandError when a value is missing.
 */

static int embed_option(const Strv *options, size_t *index, struct embed_choice *choice)
{
	const char *option = options->items[*index];
	const char *next = *index + 1 < options->len ? options->items[*index + 1] : NULL;

	if (sp_streq(option, "--offload") || sp_streq(option, "--allow-offload")) {
		choice->offload = true;
		choice->opts.allow_offload = true;
		(*index)++;

		if (sp_streq(option, "--offload") && next && !sp_startswith(next, "--")) {
			choice->opts.target = next;
			(*index)++;
		}

		return 1;
	}

	if (sp_streq(option, "--local")) {
		choice->local = true;
		(*index)++;

		return 1;
	}

	if (sp_streq(option, "--embed-model") || sp_streq(option, "--embed-revision")) {
		if (!next)
			return SP_RAISE_INT(&StandardCommandError, "%s needs a value", option);

		if (sp_streq(option, "--embed-model"))
			choice->opts.model_id = next;
		else
			choice->opts.model_revision = next;

		*index += 2;

		return 1;
	}

	return 0;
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
 * @param choice         How the command's options say to embed.
 * @param error          Receives why no index was built.
 * @return The manifest; NULL when not built (see `error`), and NULL with a
 *         pending error on failure.
 */

static StandardVectorIndexManifest *build_vector_index(StandardOperator *op,
								  const char *standard_id,
								  const char *revision,
								  const struct embed_choice *choice,
								  const char **error)
{
	struct standard_vector_index_embedder_opts opts = choice->opts;
	StandardIngestionManifest *source;
	StandardEmbedder *embedder;
	StandardVectorIndexManifest *manifest;
	const char *origin;

	*error = NULL;
	source = op->store->load_manifest(standard_id, revision);

	if (!source)
		return NULL;

	origin = source->source_origin;
	standard_progress_report(op->progress, op->progress_ctx, "preparing embedder", NULL, NULL);

	/* --offload with no host names the one the corpora embed on. */

	if (choice->offload && sp_empty(opts.target)) {
		opts.target = sp_strip(sp_env_get("SPEAR_STANDARD_EMBED_REMOTE", ""));

		if (sp_empty(opts.target))
			opts.target = embedding_remote_target();

		if (sp_empty(opts.target)) {
			*error = "not built: --offload found no GPU host (name one after it, or "
				 "configure the corpora's in active-embed-remote.conf of the "
				 "configuration directory)";

			return NULL;
		}
	}

	if (choice->local)
		opts.target = "";

	embedder = standard_vector_index_embedder(origin, &opts);

	if (!embedder) {
		if (!sp_err())
			return NULL;

		goto failed;
	}

	/*
	 * Embedding a whole corpus on this machine's CPU saturates it for what
	 * the GPU host does in seconds: skipped unless a device was named.
	 */

	if (sp_empty(embedder->target) && !choice->local &&
	    sp_streq(sp_env_get("SPEAR_STANDARD_EMBED_DEVICE", "cpu"), "cpu")) {
		*error = "not built: this would embed the corpus on this machine; pass "
			 "--offload to embed it on the GPU host, or --local to embed it here";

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
	"use", "rebuild", "license", "verify", "candidates", "promote-candidate", "approve",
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

static Strv *starting(const Strv *values, const char *text)
{
	Set *found = Set::create();

	for (size_t i = 0; i < values->len; i++) {
		if (sp_startswith(values->items[i], text))
			Set::add(found, values->items[i]);
	}

	return found->sorted();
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

Strv *standard_commands_complete_standard(const Strv *words,
						    const char *text,
						    StandardStore *store)
{
	const Strv *modes = StandardStore::retrieval_modes();
	Strv *values = Strv::create(), *args, *positional;
	Vec *stored;
	const char *action, *last;
	bool targeted = false;

	if (!words->len) {
		for (const struct standard_commands_action *a = standard_actions; a->name; a++)
			values->push(a->name);

		values->push("help");

		return starting(values, text);
	}

	action = words->items[0];
	args = Strv::slice(words, 1, SP_END);

	if (sp_streq(action, "help")) {
		if (args->len)
			return Strv::create();

		for (const struct standard_commands_action *a = standard_actions; a->name; a++)
			values->push(a->name);

		return starting(values, text);
	}
	last = args->len ? args->items[args->len - 1] : NULL;
	stored = store->list_standards();

	if (!stored) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();
		stored = Vec::create();
	}

	if (sp_streq(action, "ingest")) {
		if (sp_streq(last, "--origin"))
			return starting(Strv::of("LICENSED_STANDARD", "PUBLIC", NULL), text);

		if (sp_streq(last, "--id") || sp_streq(last, "--revision"))
			return Strv::create();

		if (!args->len)
			return Strv::create();

		return starting(Strv::of("--id", "--revision", "--origin", "--retain-pdf",
					   "--licensed-to", "--offload", "--local", "--embed-model",
					   "--embed-revision", "--candidate", "--layout", NULL),
				text);
	}

	for (size_t i = 0; i < SP_ARRAY_LEN(targeted_actions); i++)
		targeted = targeted || sp_streq(action, targeted_actions[i]);

	if (!targeted)
		return Strv::create();

	positional = Strv::create();

	for (size_t i = 0; i < args->len; i++) {
		if (!sp_startswith(args->items[i], "--"))
			positional->push(args->items[i]);
	}

	if (!positional->len) {
		for (size_t i = 0; i < stored->len; i++)
			values->push(SP_VEC_AT(StandardStoreRevision, stored,
						       i)->standard_id);

		if (sp_streq(action, "retrieval"))
			values->extend(modes);

		return starting(values, text);
	}

	if (positional->len == 1) {
		if (sp_streq(action, "retrieval") && modes->contains(positional->items[0]))
			return starting(Strv::of("--completion", NULL), text);

		for (size_t i = 0; i < stored->len; i++) {
			StandardStoreRevision *item = static_cast<StandardStoreRevision*>(stored->items[i]);

			if (sp_streq(item->standard_id, positional->items[0]))
				values->push(item->revision);
		}

		return starting(values, text);
	}

	if (sp_streq(action, "retrieval")) {
		if (sp_streq(last, "--completion"))
			return Strv::create();

		if (positional->len == 2)
			values->extend(modes);

		values->push("--completion");

		return starting(values, text);
	}

	if (sp_streq(action, "rebuild"))
		return starting(Strv::of("--offload", "--local", "--embed-model", "--embed-revision",
					 NULL), text);

	return Strv::create();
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

static int target(StandardOperator *op, const Strv *args,
		  const char **standard_id, const char **revision)
{
	StandardBinding *active;

	if (args->len) {
		*standard_id = args->items[0];
		*revision = args->items[1];

		return 0;
	}

	active = op->active_binding();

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

static char *render_candidate(StandardOperator *op, const char *standard_id,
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

static char *build_structure(StandardOperator *op, const char *standard_id,
			     const char *revision)
{
	struct standard_commands_load_structure_set_result *set;
	StandardApprovalStore *approval_store;
	StandardSemanticSet *semantics;
	StandardSemanticManifest *semantic_manifest;
	Map *approvals = NULL;
	Vec *units;
	Set *source_ids;
	Strv *lines, *reasons_sorted;
	sp_val *refused = NULL, *reasons;
	const char *layout_fingerprint, *corpus;
	int64_t approved = 0;

	set = standard_commands_load_structure_set(op->store, standard_id, revision);

	if (!set)
		goto failed;

	approval_store = StandardApprovalStore::create(op->store);

	if (approval_store->load(standard_id, revision, &approvals,
					 &refused) < 0)
		goto failed;

	if (!spv_has(set->layout, "layout_fingerprint"))
		return static_cast<char*>(sp_raise(&KeyError, "'layout_fingerprint'"));

	layout_fingerprint = text_of(spv_get(set->layout, "layout_fingerprint"));
	corpus = set->corpus->corpus_manifest_sha256;
	units = op->store->load_units(standard_id, revision);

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

	source_ids = Set::create();

	for (size_t i = 0; i < units->len; i++)
		Set::add(source_ids, SP_VEC_AT(StandardDocumentUnit, units,
						 i)->source_id);

	if (standard_semantic_validate_semantics(semantics, set->structures, source_ids, corpus,
						 layout_fingerprint,
						 set->manifest->structure_fingerprint) < 0)
		goto failed;

	for (size_t i = 0; approvals && i < approvals->len; i++) {
		if ((static_cast<const StandardBitfieldApproval*>(approvals->entries[i].value))->approves())
			approved++;
	}

	semantic_manifest = StandardSemanticStore::build_semantic_manifest(
		semantics, standard_id, revision, corpus, layout_fingerprint,
		set->manifest->structure_fingerprint, approved, NULL);

	if (!semantic_manifest ||
	    !(StandardSemanticStore::create(op->store))->save(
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

	lines = Strv::of(
		sp_fmt("Built semantic structure for %s %s.", standard_id, revision),
		sp_fmt("Bitfield candidates:    %zu", set->structures->bitfields->len),
		spv_len(refused) ? sp_fmt("Human approvals usable: %zu (%zu refused)",
					  Map::get_len(approvals), spv_len(refused))
				 : sp_fmt("Human approvals usable: %zu", Map::get_len(approvals)),
		sp_fmt("Bitfield definitions:   %lld",
		       (long long)semantic_manifest->bitfield_definition_count),
		sp_fmt("Field definitions:      %lld",
		       (long long)semantic_manifest->field_definition_count),
		sp_fmt("Packet definitions:     %lld",
		       (long long)semantic_manifest->packet_definition_count),
		sp_fmt("Blocked candidates:     %lld", (long long)semantic_manifest->blocked_count),
		NULL);
	reasons_sorted = spv_keys(reasons)->sorted();

	for (size_t i = 0; i < reasons_sorted->len; i++)
		lines->push(sp_fmt("  %s: %lld", reasons_sorted->items[i],
					   (long long)spv_get_int(reasons, reasons_sorted->items[i],
								  0)));

	lines->push(sp_fmt("Semantic fingerprint: %s",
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

static char *approve(StandardOperator *op, const char *standard_id,
		     const char *revision, const char *reviewer)
{
	StandardReview *review;
	StandardIngestionManifest *manifest, *updated;
	sp_val *summary, *blocking, *evidence;
	const char *reviewed_at;

	/* Loading verifies the corpus and refuses a review of another generation. */

	review = StandardReview::load(op->store, standard_id, revision, NULL, reviewer);

	if (!review) {
		if (sp_err_is(&StandardReviewError) || sp_err_is(&StandardStoreError) ||
		    sp_err_is(&FileNotFoundError))
			return static_cast<char*>(wrap_error("approval refused: "));

		return NULL;
	}

	summary = review->summary();

	if (!review->is_complete())
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"approval refused: %lld of %lld review rows are not human-reviewed",
				(long long)spv_get_int(summary, "UNREVIEWED", 0),
				(long long)spv_get_int(summary, "TOTAL", 0)));

	blocking = review->blocking();

	if (spv_len(blocking)) {
		Strv *detail = Strv::create();
		const char *key;
		sp_val *value;

		SPV_DICT_FOREACH(blocking, key, value)
			detail->push(sp_fmt("%s=%lld", key,
						    (long long)spv_as_int(value, 0)));

		return static_cast<char*>(sp_raise(&StandardCommandError,
				"approval refused: review findings block approval (%s)",
				sp_join(", ", detail)));
	}

	manifest = op->store->load_manifest(standard_id, revision);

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
	updated = op->store->record_human_validation(standard_id, revision,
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

static const char *vector_outcome(const StandardVectorIndexManifest *vector,
				  const char *error)
{
	if (vector)
		return vector->vector_index_fingerprint;

	return or_str(error, "not configured");
}

/**
 * @brief Says what a document is, and who holds its licence when that is said.
 *
 * @param manifest  The document's manifest.
 * @return "LICENSED_STANDARD, licensed to reds", or the origin alone.
 */

static char *origin_label(const StandardIngestionManifest *manifest)
{
	if (sp_empty(manifest->licensed_to))
		return sp_strdup(manifest->source_origin);

	return sp_fmt("%s, licensed to %s", manifest->source_origin, manifest->licensed_to);
}

/**
 * @brief Checks a licensee's name.
 *
 * The name is matched against an image profile, so it is one lower-case word.
 *
 * @param licensee  The name.
 * @return 0, or -1 with a pending error.
 * @exception StandardCommandError when the name is not one lower-case word.
 */

static int check_licensee(const char *licensee)
{
	size_t len = strlen(licensee);

	if (!len || len > 64 || !islower((unsigned char)licensee[0]))
		goto bad;

	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)licensee[i];

		if (!islower(c) && !isdigit(c) && c != '-' && c != '_')
			goto bad;
	}

	return 0;

bad:
	return SP_RAISE_INT(&StandardCommandError,
			    "licensee '%s': one lower-case word, e.g. reds", licensee);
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

static char *action_list(StandardOperator *op)
{
	Vec *values = op->store->list_standards();
	StandardBinding *bound;
	Vec *companions;
	Set *companion_keys = Set::create();
	Strv *lines;

	if (!values)
		return NULL;

	if (!values->len)
		return sp_strdup("No standards ingested.");

	bound = op->active_binding();

	if (!bound && sp_err()) {
		if (!sp_err_is(&Exception))
			return NULL;

		sp_err_clear();
	}

	companions = op->companion_bindings();

	if (!companions) {
		if (!sp_err_is(&Exception))
			return NULL;

		sp_err_clear();
		companions = Vec::create();
	}

	for (size_t i = 0; i < companions->len; i++) {
		StandardBinding *item = static_cast<StandardBinding*>(companions->items[i]);

		Set::add(companion_keys, sp_fmt("%s\n%s", item->standard_id, item->revision));
	}

	lines = Strv::of("Available standards:", NULL);

	for (size_t i = 0; i < values->len; i++) {
		StandardStoreRevision *value = static_cast<StandardStoreRevision*>(values->items[i]);
		StandardIngestionManifest *manifest;
		const char *mark = "";

		if (bound && sp_streq(bound->standard_id, value->standard_id) &&
		    sp_streq(bound->revision, value->revision))
			mark = "  <- bound";
		else if (Set::has(companion_keys,
				    sp_fmt("%s\n%s", value->standard_id, value->revision)))
			mark = "  <- companion";

		lines->push(sp_fmt("\n  %s %s%s", value->standard_id, value->revision,
					   mark));

		/*
		 * A manifest that cannot be read is reported rather than skipped:
		 * a document whose parameters are unknown is what a reader most
		 * needs to be told about.
		 */

		manifest = op->store->load_manifest(value->standard_id,
							value->revision);

		if (!manifest) {
			if (!sp_err_is(&Exception))
				return NULL;

			lines->push(sp_fmt("    manifest unreadable (%s)",
						   sp_err_type()->name));
			sp_err_clear();
			continue;
		}

		lines->push(sp_fmt("    origin      %s  ·  %s", origin_label(manifest),
					   manifest->raw_pdf_retained
						   ? "the document itself is retained"
						   : "extraction only"));
		lines->push(sp_fmt("    extractor   %s", manifest->extractor_version));
		lines->push(sp_fmt("    corpus      %lld units  ·  %lld requirements  ·  "
					   "%lld recommendations  ·  %lld pages",
					   (long long)manifest->canonical_unit_count,
					   (long long)manifest->requirement_count,
					   (long long)manifest->recommendation_count,
					   (long long)manifest->page_count));
		lines->push(sp_fmt("    validation  %s", human_validation_status_str(
						   manifest->human_validation_status)));

		if (manifest->extraction_errors && manifest->extraction_errors->len)
			lines->push(sp_fmt("    errors      %zu at extraction",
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

static char *action_status(StandardOperator *op)
{
	StandardBinding *binding = op->active_binding();
	StandardIngestionManifest *manifest;
	StandardVectorIndexManifest *vector = NULL;
	StandardCrossReferenceIndexManifest *crossrefs = NULL;
	Vec *companions;
	Strv *lines, *disclosure_lines;
	sp_val *disclosures;
	const char *vector_status, *crossref_status, *state, *summary, *candidates;

	if (!binding) {
		if (sp_err_is(&StandardCommandError)) {
			const char *reason = sp_err_msg();

			sp_err_clear();

			return op->stale_binding_status(reason);
		}

		if (sp_err())
			return NULL;

		return sp_strdup("Active standard: none");
	}

	manifest = op->store->load_manifest(binding->standard_id,
						binding->revision);

	if (!manifest)
		return NULL;

	/*
	 * Vector search and cross references are optional companions to the
	 * lexical index; each reports its own absence. A missing vector index
	 * is the normal state when no embedding model is configured.
	 */

	if (op->store->load_vector_index(binding->standard_id, binding->revision,
					     false, &vector, NULL) == 0) {
		vector_status = sp_fmt("Vector: READY\nmodel: %s\nmodel revision: %s",
				       vector->embedding_model_id,
				       vector->embedding_model_revision);
	} else if (sp_err_is(&FileNotFoundError)) {
		sp_err_clear();

		if (sp_streq(manifest->source_origin, STANDARD_VECTOR_INDEX_LICENSED_ORIGIN))
			vector_status = "Vector: NOT BUILT (lexical retrieval; /standard rebuild "
					"--offload embeds it on the GPU host, which receives the "
					"text of this licensed standard, or --local here)";
		else
			vector_status = "Vector: NOT BUILT (lexical retrieval; /standard rebuild "
					"--offload embeds it on the GPU host, --local here)";
	} else if (sp_err_is(&Exception)) {
		vector_status = sp_fmt("Vector: UNAVAILABLE (%s)", sp_err_type()->name);
		sp_err_clear();
	} else {
		return NULL;
	}

	if (op->store->load_cross_reference_index(binding->standard_id,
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

	disclosure_lines = Strv::of(sp_fmt("Origin: %s", origin_label(manifest)), NULL);

	for (size_t i = 0; i < spv_len(disclosures); i++) {
		sp_val *item = spv_at(disclosures, (int64_t)i);

		disclosure_lines->push(
			     sp_fmt("⚠ text sent off this machine: %s on %s (%s units, %s, "
				    "operator override)",
				    text_of(spv_get(item, "target")), text_of(spv_get(item, "at")),
				    text_of(spv_get(item, "unit_count")),
				    text_of(spv_get(item, "model_id"))));
	}

	state = op->store->index_state(binding->standard_id, binding->revision);

	if (!state)
		return NULL;

	summary = standard_commands_retrieval_summary(op->store, binding->standard_id,
						      binding->revision);

	if (!summary)
		return NULL;

	candidates = op->candidate_summary(binding->standard_id,
							 binding->revision);

	if (!candidates)
		return NULL;

	companions = op->companion_bindings();

	if (!companions)
		return NULL;

	lines = Strv::of(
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
		StandardBinding *item = static_cast<StandardBinding*>(companions->items[i]);

		lines->push(sp_fmt("Companion: %s %s", item->standard_id, item->revision));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Carries out `/standard license`.
 *
 * Without a licensee it shows the one recorded; --none forgets it.
 *
 * @param op    The operator.
 * @param args  The action's arguments.
 * @return The report; NULL with a pending error.
 */

static char *action_license(StandardOperator *op, const Strv *args)
{
	const char *usage = "usage: /standard license <id> <revision> [<licensee>|--none]";
	const char *licensee;
	StandardIngestionManifest *manifest;

	if (args->len != 2 && args->len != 3)
		return static_cast<char*>(sp_raise(&StandardCommandError, "%s", usage));

	manifest = op->store->load_manifest(args->items[0], args->items[1]);

	if (!manifest)
		return NULL;

	if (args->len == 2)
		return sp_fmt("%s %s: %s", args->items[0], args->items[1], origin_label(manifest));

	licensee = sp_streq(args->items[2], "--none") ? NULL : args->items[2];

	if (licensee && check_licensee(licensee) < 0)
		return NULL;

	if (licensee && !sp_streq(manifest->source_origin, STANDARD_VECTOR_INDEX_LICENSED_ORIGIN))
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"%s %s is %s: a licensee applies to a LICENSED_STANDARD",
				args->items[0], args->items[1], manifest->source_origin));

	if (op->store->set_licensee(args->items[0], args->items[1], licensee) < 0)
		return NULL;

	if (!licensee)
		return sp_fmt("%s %s: no licensee recorded; it stays out of every image but a "
			      "private one.", args->items[0], args->items[1]);

	return sp_fmt("%s %s: licensed to %s; a --profile %s image carries it, a public one "
		      "never.", args->items[0], args->items[1], licensee, licensee);
}

/**
 * @brief Carries out `/standard rebuild`.
 *
 * @param op    The operator.
 * @param args  The action's arguments.
 * @return The report; NULL with a pending error.
 */

static char *action_rebuild(StandardOperator *op, const Strv *args)
{
	const char *usage = "usage: /standard rebuild [<id> <revision>] " EMBED_OPTIONS_USAGE;
	Strv *rest = Strv::create();
	const char *standard_id, *revision, *vector_error;
	StandardIndexManifest *index;
	StandardCrossReferenceIndexManifest *crossrefs;
	StandardVectorIndexManifest *vector;
	StandardBinding *active;
	struct embed_choice choice = {};
	size_t i = 0;

	while (i < args->len) {
		int taken = embed_option(args, &i, &choice);

		if (taken < 0)
			return NULL;

		if (!taken) {
			if (sp_startswith(args->items[i], "--"))
				return static_cast<char*>(sp_raise(&StandardCommandError, "%s", usage));

			rest->push(args->items[i++]);
		}
	}

	if (rest->len != 0 && rest->len != 2)
		return static_cast<char*>(sp_raise(&StandardCommandError, "%s", usage));

	if (rest->len) {
		standard_id = rest->items[0];
		revision = rest->items[1];
	} else {
		active = op->active_binding();

		if (!active) {
			if (sp_err())
				return NULL;

			return static_cast<char*>(sp_raise(&StandardCommandError, "no active standard to rebuild"));
		}

		standard_id = active->standard_id;
		revision = active->revision;
	}

	index = StandardRetrieval::rebuild_lexical_index(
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

	vector = build_vector_index(op, standard_id, revision, &choice, &vector_error);

	if (!vector && sp_err())
		return NULL;

	/*
	 * Rebinding refreshes the retrieval fingerprint the new indexes carry,
	 * but only for the revision that is actually bound right now.
	 */

	active = op->active_binding();

	if (!active && sp_err())
		return NULL;

	if (active && sp_streq(active->standard_id, standard_id) &&
	    sp_streq(active->revision, revision) &&
	    !op->use(standard_id, revision))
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

static char *action_retrieval(StandardOperator *op, const Strv *args)
{
	const char *usage = "usage: /standard retrieval [<id> <revision>] [lexical|vector|hybrid] "
			    "[--completion <n>]";
	Strv *rest = args->copy();
	const char *standard_id, *revision, *mode = NULL;
	bool has_completion = false;
	int64_t completion = 0;
	ssize_t at = Strv::index(rest, "--completion");
	char *summary;

	if (at >= 0) {
		if ((size_t)at + 1 >= rest->len ||
		    !sp_parse_int(rest->items[at + 1], &completion) || completion < 0)
			return static_cast<char*>(sp_raise(&StandardCommandError, "%s", usage));

		has_completion = true;
		rest->pop(at);
		rest->pop(at);
	}

	if (rest->len == 1 || rest->len == 3) {
		mode = sp_lower(rest->items[rest->len - 1]);
		rest->pop(-1);

		if (!(StandardStore::retrieval_modes())->contains(mode))
			return static_cast<char*>(sp_raise(&StandardCommandError, "%s", usage));
	}

	if (rest->len == 2) {
		standard_id = rest->items[0];
		revision = rest->items[1];
	} else if (!rest->len) {
		StandardBinding *active = op->active_binding();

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
		sp_val *current = op->store->load_retrieval_settings(standard_id,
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

		if (op->store->save_retrieval_settings(standard_id, revision,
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

static char *action_ingest(StandardOperator *op, const Strv *args)
{
	const char *pdf, *standard_id = NULL, *revision = NULL, *origin = NULL;
	const char *reclassified = NULL, *vector_error, *licensee = NULL;
	bool retain = false, candidate = false, layout = false;
	struct embed_choice choice = {};
	int taken;
	StandardIngestionManifest *manifest;
	StandardIndexManifest *lexical;
	StandardCrossReferenceIndexManifest *crossrefs;
	StandardVectorIndexManifest *vector;
	Strv *options;
	size_t index = 0;

	if (!args->len)
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"usage: /standard ingest <pdf> --id <id> --revision <revision> "
				"[--retain-pdf] [--origin LICENSED_STANDARD|PUBLIC] "
				EMBED_OPTIONS_USAGE));

	pdf = args->items[0];
	options = Strv::slice(args, 1, SP_END);

	while (index < options->len) {
		const char *option = options->items[index];

		taken = embed_option(options, &index, &choice);

		if (taken < 0)
			return NULL;

		if (taken) {
			continue;
		} else if (sp_streq(option, "--retain-pdf")) {
			retain = true;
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
		} else if (sp_streq(option, "--licensed-to") && index + 1 < options->len) {
			licensee = options->items[index + 1];

			if (check_licensee(licensee) < 0)
				return NULL;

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

	if (licensee && origin && !sp_streq(origin, "LICENSED_STANDARD"))
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"--licensed-to applies to a LICENSED_STANDARD"));

	/* Ingesting a revision again keeps who holds its licence. */

	if (!licensee) {
		StandardIngestionManifest *previous = op->store->load_manifest(standard_id,
										revision);

		if (previous)
			licensee = previous->licensed_to;
		else
			sp_err_clear();
	}

	manifest = standard_ingest_ingest_pdf(
		op->store, pdf, standard_id, revision,
		SP_TEMP(struct standard_ingest_ingest_pdf_opts, {
			.retain_pdf = retain,
			.source_origin = or_str(origin, "LICENSED_STANDARD"),
			.progress = op->progress, .progress_ctx = op->progress_ctx }));

	if (!manifest)
		return NULL;

	if (origin && !sp_streq(manifest->source_origin, origin)) {
		reclassified = op->store->reclassify_origin(standard_id, revision,
								origin);

		if (!reclassified)
			return NULL;

		manifest = op->store->load_manifest(standard_id, revision);

		if (!manifest)
			return NULL;
	}

	if (!sp_empty(licensee) &&
	    sp_streq(manifest->source_origin, STANDARD_VECTOR_INDEX_LICENSED_ORIGIN)) {
		if (op->store->set_licensee(standard_id, revision, licensee) < 0)
			return NULL;

		manifest = op->store->load_manifest(standard_id, revision);

		if (!manifest)
			return NULL;
	}

	lexical = StandardRetrieval::rebuild_lexical_index(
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

	vector = build_vector_index(op, standard_id, revision, &choice, &vector_error);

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
				       origin_label(manifest))
			      : sp_fmt("Origin: %s", origin_label(manifest)),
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

static char *action_candidates(StandardOperator *op, const Strv *args)
{
	const char *standard_id, *revision;
	Strv *names, *lines;

	if (args->len != 0 && args->len != 2)
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"usage: /standard candidates [<id> <revision>]"));

	if (target(op, args, &standard_id, &revision) < 0)
		return NULL;

	names = op->store->list_candidates(standard_id, revision);

	if (!names)
		return NULL;

	if (!names->len)
		return sp_fmt("No candidate corpora for %s %s.", standard_id, revision);

	lines = Strv::of(sp_fmt("Candidates for %s %s:", standard_id, revision), NULL);

	for (size_t i = 0; i < names->len; i++)
		lines->push(op->candidate_report(standard_id, revision,
								       names->items[i]));

	lines->push("Promotion replaces the active corpus and requires operator review:");
	lines->push(sp_fmt("  /standard promote-candidate %s %s %s", standard_id,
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

static char *action_promote(StandardOperator *op, const Strv *args)
{
	StandardIngestionManifest *previous, *manifest = NULL;
	StandardBinding *bound;
	const char *standard_id, *revision, *candidate_id;
	bool unbound;

	if (args->len != 3)
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"usage: /standard promote-candidate <id> <revision> "
				"<candidate-id>"));

	standard_id = args->items[0];
	revision = args->items[1];
	candidate_id = args->items[2];
	previous = op->store->load_manifest(standard_id, revision);

	if (previous)
		manifest = op->store->promote_candidate(standard_id, revision,
							    candidate_id);

	if (!manifest) {
		if (sp_err_is(&StandardStoreError) || sp_err_is(&FileNotFoundError))
			return static_cast<char*>(wrap_error("promotion refused: "));

		return NULL;
	}

	bound = op->active_binding();

	if (!bound && sp_err()) {
		/* Already failing closed. */

		if (!sp_err_is(&StandardCommandError))
			return NULL;

		sp_err_clear();
	}

	unbound = !bound || (sp_streq(bound->standard_id, standard_id) &&
			     sp_streq(bound->revision, revision));

	if (unbound && op->unbind() < 0)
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

static char *action_verify(StandardOperator *op, const Strv *args)
{
	const char *standard_id, *revision, *key;
	Strv *lines;
	Vec *units;
	sp_val *integrity, *report, *value, *rate, *missing, *disagreements;
	char *agreement;

	if (args->len != 0 && args->len != 2)
		return static_cast<char*>(sp_raise(&StandardCommandError, "usage: /standard verify [<id> <revision>]"));

	if (target(op, args, &standard_id, &revision) < 0)
		return NULL;

	/* Everything checked in full: this is the command that exists to find out. */

	integrity = op->store->verify_everything(standard_id, revision);

	if (!integrity)
		return NULL;

	lines = Strv::of(sp_fmt("Integrity of %s %s (checked in full):", standard_id,
				  revision), NULL);

	SPV_DICT_FOREACH(integrity, key, value)
		lines->push(sp_fmt("  %s: %s", sp_ljust(key, 10, ' '), text_of(value)));

	lines->push("");
	units = op->store->load_units(standard_id, revision);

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

	lines->push(sp_fmt("Contents cross-check for %s %s:", standard_id, revision));
	lines->push(sp_fmt("  clauses in the contents table : %s",
				   text_of(spv_get(report, "contents_entries_with_a_page"))));
	lines->push(sp_fmt("  clause headings detected      : %s",
				   text_of(spv_get(report, "headings_detected"))));
	lines->push(sp_fmt("  comparable clauses            : %s",
				   text_of(spv_get(report, "clauses_in_both"))));
	lines->push(sp_fmt("  printed-page offset           : %s",
				   text_of(spv_get(report, "printed_page_offset"))));
	lines->push(agreement);
	lines->push(sp_fmt("  advertised but not detected   : %zu%s", spv_len(missing),
				   spv_truthy(missing) ? sp_fmt(" %s", spv_repr(missing)) : ""));
	disagreements = spv_get(report, "disagreements");

	for (size_t i = 0; i < spv_len(disagreements); i++) {
		sp_val *item = spv_at(disagreements, (int64_t)i);

		lines->push(sp_fmt("    clause %s: contents p%s (= p%s) but detected p%s "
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

static char *action_approve_bitfield(StandardOperator *op, const Strv *args)
{
	const char *usage = "usage: /standard approve-bitfield <id> <revision> <candidate-id> "
			    "<verdict> <role,role,...> [--accept-link <link-id>[=ROLE]] "
			    "[--decline-link <link-id>] [<packet-identity>]";
	Strv *accept = Strv::create(), *decline = Strv::create(), *rest = Strv::create();
	Strv *span_roles = Strv::create(), *pieces, *lines;
	Map *link_roles = Map::create();
	StandardBitfieldApproval *approval;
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
			(sp_streq(token, "--accept-link") ? accept : decline)->push(value);

			if (*role)
				link_roles->set(value, sp_upper(sp_strip(role)));
		} else {
			rest->push(token);
		}
	}

	if (rest->len > 1)
		return static_cast<char*>(sp_raise(&StandardCommandError, "%s", usage));

	pieces = sp_split(args->items[4], ",");

	for (size_t j = 0; j < pieces->len; j++) {
		if (*sp_strip(pieces->items[j]))
			span_roles->push(sp_strip(pieces->items[j]));
	}

	approval = (StandardApprovalStore::create(op->store))->approve(args->items[0], args->items[1],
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

	lines = Strv::of(sp_fmt("Recorded %s for %s.", approval->verdict, approval->candidate_id),
			   !sp_empty(approval->supersedes) ? "Transition: REAPPROVAL"
							   : "Transition: INITIAL_APPROVAL",
			   sp_fmt("New event: %s", text_or_none(approval->event_id)), NULL);

	if (!sp_empty(approval->supersedes))
		lines->push(sp_fmt("Supersedes: %s", approval->supersedes));

	lines->push(sp_fmt("Reviewer: %s at %s", approval->reviewer,
				   approval->reviewed_at));
	lines->push(sp_fmt("Geometry: %s", approval->structure_fingerprint));
	lines->push(sp_fmt("Diagram field roles: %s", sp_join(", ", approval->span_roles)));

	for (size_t j = 0; approval->reviewed_links && j < approval->reviewed_links->len; j++) {
		StandardReviewedLink *item = static_cast<StandardReviewedLink*>(approval->reviewed_links->items[j]);

		lines->push(sp_fmt("Normative link %s: %s (bits %lld..%lld, word %s, "
					   "source %s)",
					   item->link_fingerprint,
					   item->accepted ? sp_fmt("ACCEPTED as %s", item->role)
							  : "DECLINED",
					   (long long)item->high_bit, (long long)item->low_bit,
					   text_of(item->word_index), item->normative_source_id));
	}

	lines->push(sp_fmt("Review evidence: %s",
				   text_or_none(approval->review_evidence_fingerprint)));
	lines->push(sp_fmt("Packet identity: %s",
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

static char *action_approval_history(StandardOperator *op, const Strv *args)
{
	StandardApprovalHistory *history;
	Vec *events;
	Map *approvals = NULL;
	Set *active = Set::create();
	Strv *lines, *keys, *carried = Strv::create();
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
	history = StandardApprovalHistory::create(op->store);
	events = history->events(standard_id, revision, candidate_id);

	if (events && (StandardApprovalStore::create(op->store))->load(
						   standard_id, revision, &approvals, NULL) == 0)
		problems = history->verify(standard_id, revision,
							    approvals);

	if (!problems) {
		if (history_refusal())
			return static_cast<char*>(wrap_error("approval history refused: "));

		return NULL;
	}

	for (size_t i = 0; approvals && i < approvals->len; i++) {
		StandardBitfieldApproval *item = static_cast<StandardBitfieldApproval*>(approvals->entries[i].value);

		if (!sp_empty(item->event_id))
			Set::add(active, item->event_id);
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
			      Map::get_len(approvals));

	lines = Strv::of(sp_fmt("Approval history%s for %s %s:", for_target, standard_id,
				  revision), NULL);

	for (size_t i = 0; i < events->len; i++) {
		StandardApprovalEvent *event = static_cast<StandardApprovalEvent*>(events->items[i]);

		bool current = Set::has(active, event->event_id);

		lines->push(sp_fmt("  %s  %s%s", event->event_id,
					   approval_event_type_str(event->event_type),
					   current ? "  [ACTIVE]" : ""));
		lines->push(sp_fmt("    %s  %s  %zu role(s)  by %s at %s",
					   event->candidate_id, event->verdict,
					   event->span_roles ? event->span_roles->len : 0,
					   event->reviewer, event->approved_at));
		lines->push(sp_fmt("    geometry %s", event->structure_fingerprint));
		status = event->evidence_status();
		lines->push(sp_fmt("    evidence %s (%s)",
					   or_str(event->review_evidence_fingerprint, "-"),
					   evidence_status_str(status)));

		if (!sp_empty(event->supersedes))
			lines->push(sp_fmt("    supersedes %s", event->supersedes));
	}

	keys = (Map::keys(approvals))->sorted();

	for (size_t i = 0; i < keys->len; i++) {
		StandardBitfieldApproval *item = static_cast<StandardBitfieldApproval*>(approvals->get(keys->items[i]));

		if (!item->event_id && (!candidate_id || sp_streq(keys->items[i], candidate_id)))
			carried->push(keys->items[i]);
	}

	if (carried->len)
		lines->push(sp_fmt("Active approvals predating the history log: %zu (%s)",
					   carried->len, sp_join(", ", carried)));

	if (!spv_len(problems)) {
		lines->push("Consistency: OK");
	} else {
		Strv *found = Strv::create();

		for (size_t i = 0; i < spv_len(problems); i++) {
			sp_val *item = spv_at(problems, (int64_t)i);

			found->push(sp_fmt("%s: %s", text_of(spv_get(item, "candidate_id")),
						   text_of(spv_get(item, "reason"))));
		}

		lines->push(sp_fmt("Consistency: %s", sp_join("; ", found)));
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

static char *action_migrate(StandardOperator *op, const Strv *args)
{
	StandardApprovalStore *approvals;
	StandardApprovalHistory *history;
	Vec *before;
	Map *active = NULL;
	Strv *rest = Strv::create(), *lines;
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

		rest->push(token);
	}

	if (rest->len != 2)
		return static_cast<char*>(sp_raise(&StandardCommandError,
				"usage: /standard migrate-approval-history <id> <revision> "
				"[--apply]"));

	standard_id = rest->items[0];
	revision = rest->items[1];
	approvals = StandardApprovalStore::create(op->store);
	history = StandardApprovalHistory::create(op->store);
	before = history->events(standard_id, revision, NULL);

	if (before && approvals->load(standard_id, revision, &active,
						   NULL) == 0)
		planned = approvals->migrate_history(standard_id, revision,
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

	lines = Strv::of(
		sp_fmt("Approval-history migration plan for %s %s:", standard_id, revision),
		sp_fmt("  Active approvals                     : %zu", Map::get_len(active)),
		sp_fmt("  Existing historical events           : %zu", before->len),
		sp_fmt("  Approvals requiring migration        : %zu", count),
		sp_fmt("  Events to create                     : %zu", count),
		sp_fmt("  Active pointers to attach            : %zu", count),
		sp_fmt("  Legacy approvals with no review evidence: %zu", legacy), NULL);

	for (size_t i = 0; i < count; i++) {
		sp_val *item = spv_at(planned, (int64_t)i);
		sp_val *evidence = spv_get(item, "review_evidence_fingerprint");

		lines->push(sp_fmt("  %s  %s  %s role(s)  by %s at %s",
					   text_of(spv_get(item, "candidate_id")),
					   text_of(spv_get(item, "verdict")),
					   text_of(spv_get(item, "roles")),
					   text_of(spv_get(item, "reviewer")),
					   text_of(spv_get(item, "approved_at"))));
		lines->push(sp_fmt("    evidence %s%s",
					   spv_truthy(evidence) ? text_of(evidence) : "<none>",
					   spv_truthy(evidence) ? ""
								: "  (predates evidence binding)"));
	}

	lines->push(count ? "Nothing was written. Re-run with --apply to record these."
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
						StandardOperator *op)
{
	Strv *parts = sp_shlex_split(command), *args;
	const char *action;
	StandardBinding *binding;

	if (!parts) {
		if (sp_err_is(&ValueError))
			return static_cast<char*>(wrap_error("invalid /standard syntax: "));

		return NULL;
	}

	if (!parts->len || !sp_streq(parts->items[0], "/standard"))
		return static_cast<char*>(sp_raise(&StandardCommandError, "not a /standard command"));

	if (parts->len < 2)
		return standard_commands_standard_help(NULL);

	action = parts->items[1];
	args = Strv::slice(parts, 2, SP_END);

	if (sp_streq(action, "help"))
		return standard_commands_standard_help(args->len ? args->items[0] : NULL);

	if (args->contains("--help") || args->contains("-h"))
		return standard_commands_standard_help(action);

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

		binding = op->use(args->items[0], args->items[1]);

		if (!binding)
			return NULL;

		return sp_fmt("Bound %s revision %s.", binding->standard_id, binding->revision);
	}

	if (sp_streq(action, "unbind")) {
		if (args->len)
			return static_cast<char*>(sp_raise(&StandardCommandError, "usage: /standard unbind"));

		if (op->unbind() < 0)
			return NULL;

		return sp_strdup("Standard binding cleared.");
	}

	if (sp_streq(action, "add")) {
		if (args->len != 2)
			return static_cast<char*>(sp_raise(&StandardCommandError,
					"usage: /standard add <id> <revision>"));

		binding = op->add_companion(args->items[0], args->items[1]);

		if (!binding)
			return NULL;

		return sp_fmt("Bound %s revision %s beside the active standard.",
			      binding->standard_id, binding->revision);
	}

	if (sp_streq(action, "drop")) {
		if (args->len != 1)
			return static_cast<char*>(sp_raise(&StandardCommandError, "usage: /standard drop <id>"));

		if (!op->drop_companion(args->items[0])) {
			if (sp_err())
				return NULL;

			return static_cast<char*>(sp_raise(&StandardCommandError, "%s is not a companion standard",
					args->items[0]));
		}

		return sp_fmt("Dropped %s.", args->items[0]);
	}

	if (sp_streq(action, "rebuild"))
		return action_rebuild(op, args);

	if (sp_streq(action, "license"))
		return action_license(op, args);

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
standard_commands_load_structure_set(StandardStore *store, const char *standard_id,
				     const char *revision)
{
	struct standard_commands_load_structure_set_result *result;
	StandardStructureManifest *manifest = NULL;
	StandardIngestionManifest *corpus;
	StandardStructureSet *structures;
	Vec *units;
	char *directory, *text, *fingerprint;
	sp_val *layout;

	if ((StandardStructureStore::create(store))->load(standard_id,
					  revision, &manifest, NULL) < 0)
		return NULL;

	corpus = store->verify_corpus(standard_id, revision, false);

	if (!corpus)
		return NULL;

	directory = StandardStoreRevision::dir(store, standard_id, revision, false);

	if (!directory)
		return NULL;

	text = sp_fs_read_text(sp_path_join(directory, "layout.json", NULL));

	if (!text)
		return NULL;

	layout = sp_json_loads(text);

	if (sp_err())
		return NULL;

	units = store->load_units(standard_id, revision);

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
