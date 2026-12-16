/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Conservative one-hop resolution of explicit standard section references. */

#include <time.h>

#include <client/standard/standard_crossrefs.h>

#include <common/sp_re.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>

/** An explicit reference in prose: "see 4.2.1", "as specified in Section 7.3". */

#define REFERENCE                                                                    \
	"\\b(?:see|refer(?:red)?\\s+to|(?:as|is)\\s+specified\\s+in)\\s+(?:Section\\s+)?" \
	"(?P<section>\\d+(?:\\.\\d+)+)\\b"

/** A bare dotted clause number. */

#define SECTION_LITERAL "\\d+(?:\\.\\d+)+"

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

bool standard_crossrefs_section_anchor(const StandardDocumentUnit *unit)
{
	char *text;

	if (sp_empty(unit->section))
		return false;

	/*
	 * An extractor that classified the heading says so; a numbered list item
	 * or a contents entry that merely starts with the digits does not.
	 */

	if (unit->schema_version >= 2)
		return unit->layout_kind == STANDARD_LAYOUT_KIND_HEADING;

	text = sp_strip(unit->text);

	return Re::match_p(sp_fmt("^%s(?:\\s|$)", Re::escape(unit->section)), 0, text) != NULL;
}

/**
 * @brief Gives the current UTC time as an ISO 8601 timestamp, to the second.
 *
 * @return "YYYY-MM-DDTHH:MM:SS+00:00".
 */

static char *utc_now_seconds(void)
{
	time_t now = time(NULL);
	struct tm tm;
	char out[64];

	gmtime_r(&now, &tm);
	strftime(out, sizeof(out), "%Y-%m-%dT%H:%M:%S+00:00", &tm);

	return sp_strdup(out);
}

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

StandardCrossReferenceIndexManifest *
standard_crossrefs_rebuild_cross_reference_index(
	StandardStore *store, const char *standard_id, const char *revision,
	const struct standard_crossrefs_rebuild_cross_reference_index_opts *opts)
{
	const char *resolver_version = STANDARD_CROSSREFS_RESOLVER_VERSION;
	const char *created_at = NULL;
	standard_progress_fn progress = NULL;
	void *progress_ctx = NULL;
	StandardIngestionManifest *source;
	StandardCrossReferenceIndexManifest *manifest;
	Vec *units;
	Map *sections;	/* section -> Vec * of units */
	Map *entries;		/* source id -> sp_val list of relations */
	Strv *ids;
	Re *reference;
	int64_t resolved = 0, ambiguous = 0, unresolved = 0;
	sp_val *sorted_entries, *counts, *index;
	char *fingerprint;

	if (opts) {
		if (opts->resolver_version)
			resolver_version = opts->resolver_version;
		created_at = opts->created_at;
		progress = opts->progress;
		progress_ctx = opts->progress_ctx;
	}

	reference = Re::compile(REFERENCE, SP_RE_I);
	if (!reference)
		return NULL;

	standard_progress_report(progress, progress_ctx, "verifying corpus", NULL, NULL);
	source = store->verify_corpus(standard_id, revision, false);
	if (!source)
		return NULL;

	units = store->load_units(standard_id, revision);
	if (!units)
		return NULL;

	sections = Map::create();
	for (size_t i = 0; i < units->len; i++) {
		StandardDocumentUnit *unit = static_cast<StandardDocumentUnit*>(units->items[i]);

		if (!sp_empty(unit->section))
			(static_cast<Vec*>(sections->setdefault(unit->section, Vec::create())))->push(unit);
	}

	entries = Map::create();
	for (size_t i = 0; i < units->len; i++) {
		StandardDocumentUnit *unit = static_cast<StandardDocumentUnit*>(units->items[i]);
		Strv *literals = unit->cross_references->copy();
		Set *known_sections = Set::create();
		Vec *matches;
		sp_val *relations = spv_list();

		standard_progress_report(progress, progress_ctx, "cross references",
					 spv_int((int64_t)i + 1), spv_int((int64_t)units->len));

		for (size_t j = 0; j < literals->len; j++) {
			if (Re::fullmatch_p(SECTION_LITERAL, 0, literals->items[j]))
				Set::add(known_sections, literals->items[j]);
		}

		matches = Re::finditer(reference, unit->text);
		for (size_t j = 0; j < matches->len; j++) {
			const Match *match = static_cast<const Match*>(matches->items[j]);
			const char *section = Match::named(match, "section");

			if (!Set::has(known_sections, section)) {
				literals->push(Match::group(match, 0));
				Set::add(known_sections, section);
			}
		}

		for (size_t j = 0; j < literals->len; j++) {
			const char *literal = literals->items[j];
			Match *match = reference->search(literal);
			const char *section = NULL;
			Vec *candidates;
			Vec *anchors = Vec::create();
			const char *status;
			sp_val *targets = spv_list();

			if (match)
				section = Match::named(match, "section");
			else if (Re::fullmatch_p(SECTION_LITERAL, 0, literal))
				section = literal;

			candidates = static_cast<Vec*>(sections->get(section ? section : ""));
			for (size_t k = 0; candidates && k < candidates->len; k++) {
				if (standard_crossrefs_section_anchor(static_cast<const StandardDocumentUnit*>(candidates->items[k])))
					anchors->push(candidates->items[k]);
			}

			if (anchors->len == 1) {
				const StandardDocumentUnit *anchor = static_cast<const StandardDocumentUnit*>(anchors->items[0]);

				status = "resolved";
				spv_append(targets, spv_str(anchor->source_id));
				resolved++;
			} else if (!candidates || candidates->len == 0) {
				status = "unresolved";
				unresolved++;
			} else {
				status = "ambiguous";
				ambiguous++;
			}

			spv_append(relations,
				   spv_dict_of("literal", spv_str(literal),
					       "section", section ? spv_str(section) : NULL,
					       "status", spv_str(status),
					       "target_source_ids", targets, NULL));
		}

		if (spv_len(relations) > 0)
			entries->set(unit->source_id, relations);
	}

	sorted_entries = spv_dict();
	ids = Map::keys(entries);
	ids->sort();
	for (size_t i = 0; i < ids->len; i++)
		spv_set(sorted_entries, ids->items[i], static_cast<sp_val*>(entries->get(ids->items[i])));

	counts = spv_dict_of("resolved", spv_int(resolved), "ambiguous", spv_int(ambiguous),
			     "unresolved", spv_int(unresolved), NULL);
	index = spv_dict_of("schema_version", spv_int(1),
			    "standard_id", spv_str(standard_id),
			    "revision", spv_str(revision),
			    "resolver_version", spv_str(resolver_version),
			    "entries", sorted_entries,
			    "counts", counts, NULL);
	fingerprint = standard_schema_sha256_json(
		spv_dict_of("resolver_version", spv_str(resolver_version),
			    "source_corpus_sha256", spv_str(source->corpus_manifest_sha256),
			    "index", index, NULL));
	if (!fingerprint)
		return NULL;

	manifest = StandardCrossReferenceIndexManifest::create();
	manifest->standard_id = standard_id;
	manifest->revision = revision;
	manifest->source_pdf_sha256 = source->source_pdf_sha256;
	manifest->source_corpus_sha256 = source->corpus_manifest_sha256;
	manifest->resolver_version = resolver_version;
	manifest->resolved_count = resolved;
	manifest->ambiguous_count = ambiguous;
	manifest->unresolved_count = unresolved;
	manifest->cross_reference_index_fingerprint = fingerprint;
	manifest->created_at = !sp_empty(created_at) ? created_at : utc_now_seconds();
	if (manifest->post_init() < 0)
		return NULL;

	if (store->save_cross_reference_index(manifest, index) < 0)
		return NULL;

	return manifest;
}
