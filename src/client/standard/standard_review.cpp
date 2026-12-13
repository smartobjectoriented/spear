/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Operator-only human review of a standard's extraction review file.
 *
 * The automated review is evidence, not approval: an operator walks the rows
 * and records a human verdict beside the automated one, never over it.
 * Normative text is shown on the operator's terminal only.
 */

#include <stdlib.h>

#include <client/standard/standard_review.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_term.h>
#include <common/sp_time.h>
#include <client/standard/standard_ingest.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>
#include <client/state/state_paths.h>

SP_EXC_DEFINE(StandardReviewError, RuntimeError);

/* What each verdict key of the terminal loop records. */

static const char *const verdict_keys[][2] = {
	{ "p", "PASS" }, { "w", "ACCEPTABLE_WARNING" }, { "f", "FAIL" }, { "n", "NEEDS_FOLLOWUP" },
};

static const char *const help_text =
	"\n"
	"  p  PASS                 w  ACCEPTABLE_WARNING\n"
	"  f  FAIL                 n  NEEDS_FOLLOWUP\n"
	"  s  skip (leave unreviewed)      u  clear this row's verdict\n"
	"  b  previous item        j  next item\n"
	"  q  save and quit        ?  this help\n";

/**
 * @brief Creates an empty row.
 *
 * @return A row with no warnings and every text field NULL.
 */

struct review_item *review_item_new(void)
{
	struct review_item *self = SP_NEW(struct review_item);

	self->warnings = sp_strv_new();
	self->content_type = "";
	self->layout_kind = "";
	self->stratum = "";
	self->review_status = STANDARD_REVIEW_UNREVIEWED;

	return self;
}

/**
 * @brief Tells whether a human has judged the row.
 *
 * @param self  The row.
 * @return true unless its review status is STANDARD_REVIEW_UNREVIEWED.
 */

bool review_item_reviewed(const struct review_item *self)
{
	return !sp_streq(self->review_status, STANDARD_REVIEW_UNREVIEWED);
}

/**
 * @brief Gives the verdicts a human may record.
 *
 * @return "PASS", "ACCEPTABLE_WARNING", "FAIL" and "NEEDS_FOLLOWUP", in that
 *         order; it must not be modified.
 */

const struct sp_strv *standard_review_human_verdicts(void)
{
	static struct sp_strv *verdicts;

	if (!verdicts)
		verdicts = sp_strv_of("PASS", "ACCEPTABLE_WARNING", "FAIL", "NEEDS_FOLLOWUP", NULL);

	return verdicts;
}

/**
 * @brief Gives the verdicts that block approval.
 *
 * @return "FAIL" and "NEEDS_FOLLOWUP"; it must not be modified.
 */

const struct sp_strv *standard_review_blocking_verdicts(void)
{
	static struct sp_strv *verdicts;

	if (!verdicts)
		verdicts = sp_strv_of("FAIL", "NEEDS_FOLLOWUP", NULL);

	return verdicts;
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
 * @brief Gives one operator identity for the whole session, never per row.
 *
 * @return SPEAR_OPERATOR, else USER, each stripped and when not blank; else
 *         the login name of the process; else "operator".
 */

const char *standard_review_default_reviewer(void)
{
	const char *names[] = { "SPEAR_OPERATOR", "USER" };
	char *user;

	for (size_t i = 0; i < SP_ARRAY_LEN(names); i++) {
		const char *value = sp_env_get(names[i], NULL);

		if (value && *sp_strip(value))
			return sp_strip(value);
	}

	user = sp_term_getuser();

	if (!user) {
		sp_err_clear();

		return "operator";
	}

	return user;
}

/**
 * @brief Writes a file durably and atomically, private to its owner.
 *
 * @param path     File to write; its directory is created when absent.
 * @param content  Bytes to write.
 * @param len      Their length.
 * @return 0, or -1 with a pending error.
 * @exception StandardReviewError when the target is a symlink.
 * @exception OSError when the file cannot be written.
 */

static int atomic_write(const char *path, const void *content, size_t len)
{
	char *parent = sp_path_parent(path);
	char *temporary = NULL;
	int fd, rc = -1;

	if (sp_fs_mkdir(parent, 0700, true, true) < 0)
		return -1;

	if (sp_fs_exists(path) && sp_fs_is_link(path))
		return SP_RAISE_INT(&StandardReviewError, "refusing to replace a symlink");

	fd = sp_fs_mkstemp(".review-", NULL, parent, &temporary);

	if (fd < 0)
		return -1;

	if (sp_fd_write_all(fd, content, len) < 0 || sp_fd_fsync(fd) < 0) {
		sp_fd_close(fd);
		goto out;
	}

	if (sp_fd_close(fd) < 0 || sp_fs_chmod(temporary, 0600) < 0 ||
	    sp_fs_replace(temporary, path) < 0 || sp_fs_fsync_dir(parent) < 0)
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
 * @brief Tells whether any warning of a unit contains a phrase.
 *
 * @param unit    The unit.
 * @param phrase  Text to look for.
 * @return true when one warning contains it.
 */

static bool warned(const struct standard_document_unit *unit, const char *phrase)
{
	for (size_t i = 0; unit->warnings && i < unit->warnings->len; i++) {
		if (sp_contains(unit->warnings->items[i], phrase))
			return true;
	}

	return false;
}

/** The strata a sample is drawn from, in the order they are sampled. */

static const char *const strata_names[] = {
	"genuine_top_level_heading",
	"genuine_deep_heading",
	"heading_accepted_by_resync",
	"demoted_reopened_clause",
	"coarse_unit",
	"contents_entry",
	"page_furniture",
	"front_matter_non_entry",
	"table_caption",
	"figure_caption",
	"columnar_row",
	"cross_page_table_continuation",
	"numbered_body_paragraph_not_a_heading",
	"annex_heading",
	"requirement",
	"recommendation",
	"definition",
	"informative",
};

/**
 * @brief Tells whether a unit belongs to one named slice of the corpus.
 *
 * The annex slice excludes front matter: a contents entry naming an appendix
 * is not an annex opener, and sampling one reviews the wrong thing.
 *
 * @param stratum  Index into strata_names.
 * @param u        The unit.
 * @return true when the unit is in that stratum.
 */

static bool in_stratum(size_t stratum, const struct standard_document_unit *u)
{
	static struct sp_re *numbered, *annex;
	bool heading = u->layout_kind == STANDARD_LAYOUT_KIND_HEADING;
	const char *section = sp_or(u->section, "");

	if (!numbered) {
		numbered = sp_re_compile(STANDARD_INGEST_NUMBERED, 0);
		annex = sp_re_compile(STANDARD_INGEST_ANNEX, SP_RE_I);
	}

	switch (stratum) {
	case 0:
		return heading && !sp_contains(sp_empty(u->section) ? "." : section, ".");
	case 1:
		return heading && sp_count(section, ".") >= 2;
	case 2:
		return heading && warned(u, "does not continue");
	case 3:
		return warned(u, "already opened earlier");
	case 4:
		return warned(u, "merges more than one");
	case 5:
		return u->is_toc_entry;
	case 6:
		return u->content_type == STANDARD_CONTENT_TYPE_PAGE_FURNITURE;
	case 7:
		return u->is_front_matter && !u->is_toc_entry;
	case 8:
		return u->content_type == STANDARD_CONTENT_TYPE_TABLE;
	case 9:
		return u->content_type == STANDARD_CONTENT_TYPE_FIGURE;
	case 10:
		return u->layout_kind == STANDARD_LAYOUT_KIND_COLUMNAR;
	case 11:
		return u->possible_table_continuation;
	case 12:
		return sp_re_match(numbered, u->text) &&
		       u->layout_kind == STANDARD_LAYOUT_KIND_PROSE;
	case 13:
		/* A body annex opener, not the contents line that lists it. */

		return sp_re_match(annex, u->text) && !u->is_front_matter &&
		       warned(u, "resets clause numbering");
	case 14:
		return u->content_type == STANDARD_CONTENT_TYPE_REQUIREMENT;
	case 15:
		return u->content_type == STANDARD_CONTENT_TYPE_RECOMMENDATION;
	case 16:
		return u->content_type == STANDARD_CONTENT_TYPE_DEFINITION;
	case 17:
		return u->content_type == STANDARD_CONTENT_TYPE_INFORMATIVE;
	}

	return false;
}

/**
 * @brief Orders units by their position in the extraction.
 *
 * @param a    First unit.
 * @param b    Second unit.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_unit_position(const void *a, const void *b, void *ctx)
{
	const struct standard_document_unit *x = static_cast<const struct standard_document_unit*>(a), *y = static_cast<const struct standard_document_unit*>(b);

	return (x->unit_position > y->unit_position) - (x->unit_position < y->unit_position);
}

/**
 * @brief Orders units by position, then page, then source id.
 *
 * @param a    First unit.
 * @param b    Second unit.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_reading_order(const void *a, const void *b, void *ctx)
{
	const struct standard_document_unit *x = static_cast<const struct standard_document_unit*>(a), *y = static_cast<const struct standard_document_unit*>(b);

	if (x->unit_position != y->unit_position)
		return x->unit_position < y->unit_position ? -1 : 1;

	if (x->page != y->page)
		return x->page < y->page ? -1 : 1;

	return strcmp(x->source_id, y->source_id);
}

/**
 * @brief Builds a stratified sample of the active corpus for review.
 *
 * Each stratum is a named slice an operator should look at (headings of
 * several kinds, contents entries, page furniture, captions, columnar rows,
 * requirements and so on); its first units in reading order are taken.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @param per_stratum  Rows per stratum, at most
 *                     (STANDARD_REVIEW_DEFAULT_SAMPLE_PER_STRATUM by default).
 * @return The review document (dict) with every row unreviewed; NULL with a
 *         pending error on failure.
 * @exception StandardStoreError when the corpus does not verify.
 * @exception FileNotFoundError when the revision is not in the store.
 */

sp_val *standard_review_build_review_sample(struct standard_store *store,
					    const char *standard_id, const char *revision,
					    int64_t per_stratum)
{
	struct standard_ingestion_manifest *manifest;
	struct sp_vec *units;
	sp_val *rows = spv_list();

	manifest = standard_store_verify_corpus(store, standard_id, revision, false);

	if (!manifest)
		return NULL;

	units = standard_store_load_units(store, standard_id, revision);

	if (!units)
		return NULL;

	units = sp_vec_copy(units);
	sp_vec_sort(units, by_unit_position, NULL);

	for (size_t s = 0; s < SP_ARRAY_LEN(strata_names); s++) {
		int64_t taken = 0;

		for (size_t i = 0; i < units->len; i++) {
			struct standard_document_unit *unit = static_cast<struct standard_document_unit*>(units->items[i]);

			if (taken >= per_stratum)
				break;

			if (!in_stratum(s, unit))
				continue;

			taken++;
			spv_append(rows, spv_dict_of(
				"reason", spv_str(strata_names[s]),
				"candidate_source_id", spv_str(unit->source_id),
				"page", spv_int(unit->page),
				"candidate_section", spv_str(unit->section),
				"content_type",
				spv_str(standard_content_type_str(unit->content_type)),
				"layout_kind", spv_str(standard_layout_kind_str(unit->layout_kind)),
				"retrievable", spv_bool(unit->retrievable),
				"is_front_matter", spv_bool(unit->is_front_matter),
				"is_toc_entry", spv_bool(unit->is_toc_entry),
				"possible_table_continuation",
				spv_bool(unit->possible_table_continuation),
				"needs_structured_review", spv_bool(unit->needs_structured_review),
				"chars", spv_int((int64_t)sp_cplen(unit->text)),
				"warnings", spv_from_strv(unit->warnings ? unit->warnings
									 : sp_strv_new()),
				"automated_verdict", NULL,
				"automated_note", NULL,
				"human_verdict", NULL,
				"review_status", spv_str(STANDARD_REVIEW_UNREVIEWED), NULL));
		}
	}

	return spv_dict_of(
		"schema_version", spv_int(STANDARD_REVIEW_REVIEW_SCHEMA_VERSION),
		"report_kind", spv_str(STANDARD_REVIEW_REVIEW_REPORT_KIND),
		"generated_at", spv_str(now()),
		"standard_id", spv_str(standard_id), "revision", spv_str(revision),
		"corpus_manifest_sha256", spv_str(manifest->corpus_manifest_sha256),
		"source_pdf_sha256", spv_str(manifest->source_pdf_sha256),
		"extractor_version", spv_str(manifest->extractor_version),
		"rows", rows, NULL);
}

/**
 * @brief Writes a document in its canonical form, atomically.
 *
 * @param path      File to write.
 * @param document  Value to write.
 * @return 0, or -1 with a pending error.
 */

static int write_canonical(const char *path, const sp_val *document)
{
	struct sp_bytes bytes = standard_schema_canonical_json(document);

	if (!bytes.data)
		return -1;

	return atomic_write(path, bytes.data, bytes.len);
}

/**
 * @brief Writes a fresh sample, keeping any existing review as history.
 *
 * An existing review file is first archived under `history/` beside it, with
 * the time in its name.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @param per_stratum  Rows per stratum, at most.
 * @param archived     Receives the path the previous review was archived
 *                     to, or NULL when there was none. May be NULL.
 * @return Path of the review file written; NULL with a pending error on
 *         failure.
 * @exception StandardReviewError when a file to replace is a symlink.
 * @exception StandardStoreError when the corpus does not verify.
 * @exception OSError when a file cannot be written.
 */

const char *standard_review_write_review_sample(struct standard_store *store,
						const char *standard_id, const char *revision,
						int64_t per_stratum, const char **archived)
{
	char *target = standard_review_review_path(store, standard_id, revision);
	char *previous = NULL;
	sp_val *document;

	if (archived)
		*archived = NULL;

	if (!target)
		return NULL;

	if (sp_fs_is_file(target) && !sp_fs_is_link(target)) {
		struct sp_bytes *content = sp_fs_read_bytes(target);

		if (!content)
			return NULL;

		previous = sp_path_join(sp_path_parent(target), "history",
					sp_fmt("%s-%s.json", sp_path_stem(target), now()), NULL);

		if (atomic_write(previous, content->data, content->len) < 0)
			return NULL;
	}

	document = standard_review_build_review_sample(store, standard_id, revision,
						       per_stratum);

	if (!document || write_canonical(target, document) < 0)
		return NULL;

	if (archived)
		*archived = previous;

	return target;
}

/**
 * @brief Gives the path of the review file of one revision.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @return `<revision dir>/evaluation/std1e-operator-review.json`; NULL with
 *         a pending error on failure.
 * @exception StandardStoreError when the identifier or the revision is not a
 *            valid path component.
 */

char *standard_review_review_path(struct standard_store *store, const char *standard_id,
				  const char *revision)
{
	char *directory = standard_store_revision_dir(store, standard_id, revision, false);

	if (!directory)
		return NULL;

	return sp_path_join(directory, "evaluation", "std1e-operator-review.json", NULL);
}

/**
 * @brief Wraps an already validated review document.
 *
 * @param store        Store the corpus is read through.
 * @param standard_id  Standard under review.
 * @param revision     Its revision.
 * @param document     Review document (dict); its rows are duplicated so the
 *                     caller's stay untouched.
 * @param path         File the review is saved to.
 * @param reviewer     Who records the verdicts; NULL or "" takes
 *                     standard_review_default_reviewer().
 * @return The review; NULL with a pending error on failure.
 * @exception KeyError when the document has no "rows".
 */

struct standard_review *standard_review_new(struct standard_store *store,
					    const char *standard_id, const char *revision,
					    const sp_val *document, const char *path,
					    const char *reviewer)
{
	struct standard_review *self;
	sp_val *rows;

	if (!spv_has(document, "rows"))
		return static_cast<struct standard_review*>(sp_raise(&KeyError, "'rows'"));

	self = SP_NEW(struct standard_review);
	self->store = store;
	self->standard_id = standard_id;
	self->revision = revision;
	self->path = path;
	self->reviewer = sp_empty(reviewer) ? standard_review_default_reviewer() : reviewer;
	self->document = spv_copy(document);
	self->rows = spv_list();
	rows = spv_get(document, "rows");

	for (size_t i = 0; i < spv_len(rows); i++)
		spv_append(self->rows, spv_copy(spv_at(rows, (int64_t)i)));

	self->ordered = NULL;

	return self;
}

/**
 * @brief Checks a parsed review file against the active corpus.
 *
 * @param raw          The parsed file.
 * @param store        Store holding the standard.
 * @param standard_id  Standard expected.
 * @param revision     Revision expected.
 * @return The document, pinned to the active corpus; NULL with a pending error.
 * @exception StandardReviewError when the file is not a usable review of
 *            this corpus.
 */

static sp_val *validated(sp_val *raw, struct standard_store *store, const char *standard_id,
			 const char *revision)
{
	struct standard_ingestion_manifest *manifest;
	sp_val *rows, *declared;
	const char *active;

	if (!spv_is_dict(raw))
		return static_cast<sp_val*>(sp_raise(&StandardReviewError, "review file must be a JSON object"));

	if (!sp_streq(spv_as_str(spv_get(raw, "report_kind")), STANDARD_REVIEW_REVIEW_REPORT_KIND))
		return static_cast<sp_val*>(sp_raise(&StandardReviewError,
				"review file is not a standard review report"));

	if (!sp_streq(spv_as_str(spv_get(raw, "standard_id")), standard_id) ||
	    !sp_streq(spv_as_str(spv_get(raw, "revision")), revision))
		return static_cast<sp_val*>(sp_raise(&StandardReviewError, "review file targets a different standard"));

	rows = spv_get(raw, "rows");

	if (!spv_is_list(rows) || !spv_len(rows))
		return static_cast<sp_val*>(sp_raise(&StandardReviewError, "review file has no rows"));

	/*
	 * The corpus is the authority: a review of an older generation must not
	 * be applied to the corpus that replaced it.
	 */

	manifest = standard_store_verify_corpus(store, standard_id, revision, false);

	if (!manifest)
		return NULL;

	active = manifest->corpus_manifest_sha256;
	declared = spv_get(raw, "corpus_manifest_sha256");

	if (!declared) {
		/*
		 * A first-generation file names the candidate it reviewed; it is
		 * accepted only when that candidate is what is active now.
		 */

		if (!sp_streq(spv_as_str(spv_get(raw, "candidate_id")),
			      standard_store_candidate_id_for(active)))
			return static_cast<sp_val*>(sp_raise(&StandardReviewError,
					"review file predates the active corpus; re-run the "
					"review"));

		raw = spv_copy(raw);
		spv_set_str(raw, "corpus_manifest_sha256", active);
	} else if (!sp_streq(spv_as_str(declared), active)) {
		return static_cast<sp_val*>(sp_raise(&StandardReviewError,
				"review file was written against a different canonical corpus"));
	}

	for (size_t index = 0; index < spv_len(rows); index++) {
		sp_val *row = spv_at(rows, (int64_t)index);
		sp_val *source_id, *status;

		if (!spv_is_dict(row))
			return static_cast<sp_val*>(sp_raise(&StandardReviewError, "row %zu is malformed", index));

		source_id = spv_get(row, "candidate_source_id");

		if (!spv_truthy(source_id))
			source_id = spv_get(row, "source_id");

		if (!spv_is_str(source_id))
			return static_cast<sp_val*>(sp_raise(&StandardReviewError, "row %zu has no source id", index));

		/*
		 * Resolved through the store, which validates the id and confines
		 * the path; any inspect_path recorded in the file is ignored.
		 */

		if (!standard_store_resolve_source(store, standard_id, revision,
						   spv_as_str(source_id))) {
			const char *message;

			if (!sp_err_is(&StandardStoreError) && !sp_err_is(&KeyError))
				return NULL;

			message = sp_err_msg();
			sp_err_clear();

			return static_cast<sp_val*>(sp_raise(&StandardReviewError,
					"row %zu names a source the corpus does not hold: %s",
					index,
					message));
		}

		status = spv_has(row, "review_status") ? spv_get(row, "review_status")
						       : spv_str(STANDARD_REVIEW_UNREVIEWED);

		if (!sp_streq(spv_as_str(status), STANDARD_REVIEW_UNREVIEWED) &&
		    !(spv_is_str(status) &&
		      sp_strv_contains(standard_review_human_verdicts(), spv_as_str(status))))
			return static_cast<sp_val*>(sp_raise(&StandardReviewError,
					"row %zu has an unknown review status", index));
	}

	return raw;
}

/**
 * @brief Loads and validates the review file of one revision.
 *
 * The corpus is the authority: a review written against another generation
 * is refused, and every row must name a source the corpus holds. A path a
 * row recorded for inspection is ignored.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @param path         Review file; NULL takes standard_review_review_path().
 * @param reviewer     Who records the verdicts; NULL takes the default.
 * @return The review; NULL with a pending error on failure.
 * @exception StandardReviewError when the file is missing, unreadable, a
 *            symlink, malformed, or about another standard or corpus.
 * @exception StandardStoreError when the corpus does not verify.
 */

struct standard_review *standard_review_load(struct standard_store *store,
					     const char *standard_id, const char *revision,
					     const char *path, const char *reviewer)
{
	const char *target = path;
	sp_val *raw, *document;
	char *text;

	if (!target) {
		target = standard_review_review_path(store, standard_id, revision);

		if (!target)
			return NULL;
	}

	if (sp_fs_is_link(target))
		return static_cast<struct standard_review*>(sp_raise(&StandardReviewError, "review file must not be a symlink"));

	text = sp_fs_read_text(target);
	raw = text ? sp_json_loads(text) : NULL;

	if (sp_err()) {
		const char *message = sp_err_msg();

		if (sp_err_is(&FileNotFoundError)) {
			sp_err_clear();

			return static_cast<struct standard_review*>(sp_raise(&StandardReviewError, "no review file at %s", target));
		}

		if (!sp_err_is(&ValueError) && !sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return static_cast<struct standard_review*>(sp_raise(&StandardReviewError, "review file is unreadable: %s", message));
	}

	document = validated(raw, store, standard_id, revision);

	if (!document)
		return NULL;

	return standard_review_new(store, standard_id, revision, document, target, reviewer);
}

/**
 * @brief Reads `row.get(key, dflt)` as a text.
 *
 * @param row   The row.
 * @param key   Key to read.
 * @param dflt  Value when the key is absent.
 * @return The text; NULL for None or a value that is not a text.
 */

static const char *row_text(const sp_val *row, const char *key, const char *dflt)
{
	if (!spv_has(row, key))
		return dflt;

	return spv_as_str(spv_get(row, key));
}

/**
 * @brief Reads one row of the review file as the operator sees it.
 *
 * @param self      The review.
 * @param position  Row position.
 * @return The row; NULL with a pending error.
 * @exception IndexError when there is no such row.
 */

static struct review_item *item_at(struct standard_review *self, int64_t position)
{
	struct review_item *item;
	sp_val *row, *source, *warnings;
	int64_t count = (int64_t)spv_len(self->rows);

	if (position < -count || position >= count)
		return static_cast<struct review_item*>(sp_raise(&IndexError, "list index out of range"));

	if (position < 0)
		position += count;

	row = spv_at(self->rows, position);
	item = review_item_new();
	source = spv_get(row, "candidate_source_id");

	if (!spv_truthy(source)) {
		if (!spv_has(row, "source_id"))
			return static_cast<struct review_item*>(sp_raise(&KeyError, "'source_id'"));

		source = spv_get(row, "source_id");
	}

	item->position = position;
	item->source_id = spv_to_str(source);
	item->page = spv_has(row, "page") ? spv_as_int(spv_get(row, "page"), 0) : 0;
	item->section = spv_as_str(spv_get(row, "candidate_section"));
	item->content_type = spv_has(row, "content_type")
				     ? spv_to_str(spv_get(row, "content_type")) : "";
	item->layout_kind = spv_has(row, "layout_kind")
				    ? spv_to_str(spv_get(row, "layout_kind")) : "";
	item->stratum = spv_has(row, "reason") ? spv_to_str(spv_get(row, "reason")) : "";
	warnings = spv_get(row, "warnings");

	for (size_t i = 0; spv_is_list(warnings) && i < spv_len(warnings); i++)
		sp_strv_push(item->warnings, spv_to_str(spv_at(warnings, (int64_t)i)));

	item->automated_verdict = row_text(row, "automated_verdict",
					   spv_as_str(spv_get(row, "review_verdict")));
	item->automated_note = row_text(row, "automated_note",
					spv_as_str(spv_get(row, "review_note")));
	item->human_verdict = spv_as_str(spv_get(row, "human_verdict"));
	item->review_status = row_text(row, "review_status", STANDARD_REVIEW_UNREVIEWED);
	item->reviewed_at = spv_as_str(spv_get(row, "reviewed_at"));
	item->reviewed_by = spv_as_str(spv_get(row, "reviewed_by"));
	item->previous_source_id = spv_as_str(spv_get(row, "old_source_id"));
	item->previous_section = spv_as_str(spv_get(row, "old_section"));

	return item;
}

/**
 * @brief Gives every row of the review.
 *
 * @param self  The review.
 * @return Vector of `struct review_item *`, in file order.
 */

struct sp_vec *standard_review_items(struct standard_review *self)
{
	struct sp_vec *items = sp_vec_new();

	for (size_t i = 0; i < spv_len(self->rows); i++) {
		struct review_item *item = item_at(self, (int64_t)i);

		/* Rows were validated on load: each one names its source. */

		if (!item) {
			sp_err_clear();
			continue;
		}

		sp_vec_push(items, item);
	}

	return items;
}

/**
 * @brief Selects the rows to walk.
 *
 * @param self             The review.
 * @param only_unreviewed  Leave out rows a human already judged.
 * @param only_warning     Keep only rows the automated review marked
 *                         ACCEPTABLE_WARNING.
 * @param stratum          Keep only rows of this stratum; NULL for all.
 * @return List of int row positions, in file order.
 */

sp_val *standard_review_select(struct standard_review *self, bool only_unreviewed,
			       bool only_warning, const char *stratum)
{
	struct sp_vec *items = standard_review_items(self);
	sp_val *chosen = spv_list();

	for (size_t i = 0; i < items->len; i++) {
		struct review_item *item = static_cast<struct review_item*>(items->items[i]);

		if (only_unreviewed && review_item_reviewed(item))
			continue;

		if (only_warning && !sp_streq(item->automated_verdict, "ACCEPTABLE_WARNING"))
			continue;

		if (stratum && !sp_streq(item->stratum, stratum))
			continue;

		spv_append(chosen, spv_int(item->position));
	}

	return chosen;
}

/**
 * @brief Gives the strata the rows were sampled from.
 *
 * @param self  The review.
 * @return The distinct stratum names, sorted.
 */

struct sp_strv *standard_review_strata(struct standard_review *self)
{
	struct sp_vec *items = standard_review_items(self);
	struct sp_set *names = sp_set_new();

	for (size_t i = 0; i < items->len; i++)
		sp_set_add(names, ((struct review_item *)items->items[i])->stratum);

	return sp_set_sorted(names);
}

/**
 * @brief Finds where to resume: the first row still awaiting a verdict.
 *
 * @param self       The review.
 * @param positions  List of int row positions, as standard_review_select()
 *                   gives.
 * @return Offset into `positions` of the first unreviewed row; 0 when every
 *         one is reviewed.
 */

int64_t standard_review_resume_at(struct standard_review *self, const sp_val *positions)
{
	for (size_t offset = 0; offset < spv_len(positions); offset++) {
		struct review_item *item =
			item_at(self, spv_as_int(spv_at(positions, (int64_t)offset), 0));

		if (!item) {
			sp_err_clear();
			continue;
		}

		if (!review_item_reviewed(item))
			return (int64_t)offset;
	}

	return 0;
}

/**
 * @brief Gives the corpus in reading order, loaded once.
 *
 * @param self  The review.
 * @return Vector of struct standard_document_unit *; NULL with a pending error.
 */

static struct sp_vec *ordered_units(struct standard_review *self)
{
	if (!self->ordered) {
		struct sp_vec *units = standard_store_load_units(self->store, self->standard_id,
								 self->revision);

		if (!units)
			return NULL;

		units = sp_vec_copy(units);
		sp_vec_sort(units, by_reading_order, NULL);
		self->ordered = units;
	}

	return self->ordered;
}

/**
 * @brief Collapses whitespace and cuts a text to a bound, marking the cut.
 *
 * @param text   Text to bound.
 * @param limit  Characters at most.
 * @return The bounded text.
 */

static char *bounded(const char *text, int64_t limit)
{
	char *collapsed = sp_join(" ", sp_split(text, NULL));

	if ((int64_t)sp_cplen(collapsed) <= limit)
		return collapsed;

	return sp_cat(sp_cpslice(collapsed, 0, limit - 1), "…", NULL);
}

/**
 * @brief Gives a bounded excerpt of a row's unit, read through the store.
 *
 * Whitespace runs are collapsed; a text over the limit is cut and ends with
 * an ellipsis.
 *
 * @param self      The review.
 * @param position  Row position.
 * @param limit     Characters at most (STANDARD_REVIEW_EXCERPT_CHARS by
 *                  default).
 * @return The excerpt; NULL with a pending error on failure.
 * @exception IndexError when there is no such row.
 * @exception StandardStoreError when the store cannot resolve the source.
 * @exception KeyError when the corpus does not hold the source.
 */

char *standard_review_excerpt(struct standard_review *self, int64_t position, int64_t limit)
{
	struct review_item *item = item_at(self, position);
	struct standard_document_unit *unit;

	if (!item)
		return NULL;

	unit = standard_store_resolve_source(self->store, self->standard_id, self->revision,
					     item->source_id);

	if (!unit)
		return NULL;

	return bounded(unit->text, limit);
}

/**
 * @brief Creates one context entry.
 *
 * @param where  "before" or "after".
 * @param text   Bounded text of the neighbour.
 * @return The entry.
 */

static struct standard_review_context_entry *context_entry(const char *where, char *text)
{
	struct standard_review_context_entry *entry =
		SP_NEW(struct standard_review_context_entry);

	entry->where = where;
	entry->text = text;

	return entry;
}

/**
 * @brief Gives the bounded text of the units just before and after a row's.
 *
 * @param self        The review.
 * @param position    Row position.
 * @param neighbours  Units on each side (STANDARD_REVIEW_CONTEXT_UNITS by
 *                    default).
 * @param limit       Characters of each at most
 *                    (STANDARD_REVIEW_CONTEXT_CHARS by default).
 * @return Vector of `struct standard_review_context_entry *`, those before
 *         first; empty when the unit is not in the corpus; NULL with a
 *         pending error on failure.
 * @exception IndexError when there is no such row.
 * @exception StandardStoreError when the units cannot be loaded.
 */

struct sp_vec *standard_review_context(struct standard_review *self, int64_t position,
				       int64_t neighbours, int64_t limit)
{
	struct review_item *item = item_at(self, position);
	struct sp_vec *ordered, *window = sp_vec_new();
	int64_t index = -1, count;

	if (!item)
		return NULL;

	ordered = ordered_units(self);

	if (!ordered)
		return NULL;

	count = (int64_t)ordered->len;

	for (int64_t i = 0; i < count; i++) {
		struct standard_document_unit *unit = static_cast<struct standard_document_unit*>(ordered->items[i]);

		if (sp_streq(unit->source_id, item->source_id)) {
			index = i;
			break;
		}
	}

	if (index < 0)
		return window;

	for (int64_t offset = index - neighbours > 0 ? index - neighbours : 0; offset < index;
	     offset++)
		sp_vec_push(window, context_entry("before", bounded(SP_VEC_AT(
			struct standard_document_unit, ordered, offset)->text, limit)));

	for (int64_t offset = index + 1; offset < count && offset < index + 1 + neighbours;
	     offset++)
		sp_vec_push(window, context_entry("after", bounded(SP_VEC_AT(
			struct standard_document_unit, ordered, offset)->text, limit)));

	return window;
}

/**
 * @brief Moves a first-schema automated verdict and note to their current names.
 *
 * A value already under the current name wins; the old names are dropped.
 *
 * @param row  The row, edited in place.
 */

static void rename_automated(sp_val *row)
{
	sp_val *verdict = spv_pop_key(row, "review_verdict");
	sp_val *note;

	if (!spv_has(row, "automated_verdict"))
		spv_set(row, "automated_verdict", verdict);

	note = spv_pop_key(row, "review_note");

	if (!spv_has(row, "automated_note"))
		spv_set(row, "automated_note", note);
}

/**
 * @brief Gives the row at a position, wrapping a negative one.
 *
 * @param self      The review.
 * @param position  Row position.
 * @return The row; NULL with a pending error.
 * @exception IndexError when there is no such row.
 */

static sp_val *row_at(struct standard_review *self, int64_t *position)
{
	int64_t count = (int64_t)spv_len(self->rows);

	if (*position < -count || *position >= count)
		return static_cast<sp_val*>(sp_raise(&IndexError, "list index out of range"));

	if (*position < 0)
		*position += count;

	return spv_at(self->rows, *position);
}

/**
 * @brief Records a human verdict on one row, beside the automated one.
 *
 * A row of the first schema has its automated verdict and note moved under
 * their current names on the way.
 *
 * @param self      The review.
 * @param position  Row position.
 * @param verdict   One of standard_review_human_verdicts().
 * @return The row as it now reads; NULL with a pending error on failure.
 * @exception StandardReviewError when the verdict is unknown.
 * @exception IndexError when there is no such row.
 */

struct review_item *standard_review_record(struct standard_review *self, int64_t position,
					   const char *verdict)
{
	sp_val *row;

	if (!sp_strv_contains(standard_review_human_verdicts(), verdict))
		return static_cast<struct review_item*>(sp_raise(&StandardReviewError, "unknown human verdict: %s", verdict));

	row = row_at(self, &position);

	if (!row)
		return NULL;

	rename_automated(row);
	spv_set_str(row, "human_verdict", verdict);
	spv_set_str(row, "review_status", verdict);
	spv_set_str(row, "reviewed_at", now());
	spv_set_str(row, "reviewed_by", self->reviewer);

	return item_at(self, position);
}

/**
 * @brief Clears the human verdict of one row.
 *
 * @param self      The review.
 * @param position  Row position.
 * @return The row as it now reads; NULL with a pending error on failure.
 * @exception IndexError when there is no such row.
 */

struct review_item *standard_review_clear(struct standard_review *self, int64_t position)
{
	sp_val *row = row_at(self, &position);

	if (!row)
		return NULL;

	spv_set(row, "human_verdict", NULL);
	spv_set_str(row, "review_status", STANDARD_REVIEW_UNREVIEWED);
	spv_set(row, "reviewed_at", NULL);
	spv_set(row, "reviewed_by", NULL);

	return item_at(self, position);
}

/**
 * @brief Counts the rows by review status.
 *
 * @param self  The review.
 * @return Dict of ints keyed "TOTAL", "UNREVIEWED" and each human verdict,
 *         in that order.
 */

sp_val *standard_review_summary(struct standard_review *self)
{
	const struct sp_strv *verdicts = standard_review_human_verdicts();
	struct sp_vec *items = standard_review_items(self);
	sp_val *counts = spv_dict_of("TOTAL", spv_int((int64_t)spv_len(self->rows)),
				     STANDARD_REVIEW_UNREVIEWED, spv_int(0), NULL);

	for (size_t i = 0; i < verdicts->len; i++)
		spv_set_int(counts, verdicts->items[i], 0);

	for (size_t i = 0; i < items->len; i++) {
		struct review_item *item = static_cast<struct review_item*>(items->items[i]);
		const char *key = review_item_reviewed(item) ? item->review_status
							     : STANDARD_REVIEW_UNREVIEWED;

		spv_set_int(counts, key, spv_get_int(counts, key, 0) + 1);
	}

	return counts;
}

/**
 * @brief Tells whether every row has a human verdict.
 *
 * @param self  The review.
 * @return true when no row is unreviewed.
 */

bool standard_review_is_complete(struct standard_review *self)
{
	struct sp_vec *items = standard_review_items(self);

	for (size_t i = 0; i < items->len; i++) {
		if (!review_item_reviewed(static_cast<const struct review_item*>(items->items[i])))
			return false;
	}

	return true;
}

/**
 * @brief Counts the verdicts that block approval.
 *
 * @param self  The review.
 * @return Dict of ints keyed by blocking verdict, holding only those that
 *         occur; empty when nothing blocks.
 */

sp_val *standard_review_blocking(struct standard_review *self)
{
	const struct sp_strv *blocking = standard_review_blocking_verdicts();
	sp_val *counts = standard_review_summary(self);
	sp_val *found = spv_dict();

	for (size_t i = 0; i < blocking->len; i++) {
		int64_t count = spv_get_int(counts, blocking->items[i], 0);

		if (count)
			spv_set_int(found, blocking->items[i], count);
	}

	return found;
}

/**
 * @brief Names the state of the approval gate.
 *
 * @param self  The review.
 * @return "REVIEW_INCOMPLETE", "APPROVAL_BLOCKED" or
 *         "ELIGIBLE_FOR_APPROVAL".
 */

const char *standard_review_approval_state(struct standard_review *self)
{
	if (!standard_review_is_complete(self))
		return "REVIEW_INCOMPLETE";

	return spv_len(standard_review_blocking(self)) ? "APPROVAL_BLOCKED"
						       : "ELIGIBLE_FOR_APPROVAL";
}

/**
 * @brief Rewrites the private review file atomically: verdicts and ids only.
 *
 * The file is durable before it replaces the previous one. A path a row
 * recorded for inspection is dropped: it is not evidence.
 *
 * @param self  The review.
 * @return Path of the file written; NULL with a pending error on failure.
 * @exception StandardReviewError when the active corpus changed during the
 *            review, or the file to replace is a symlink.
 * @exception StandardStoreError when the corpus does not verify.
 * @exception OSError when the file cannot be written.
 */

const char *standard_review_save(struct standard_review *self)
{
	struct standard_ingestion_manifest *manifest;
	sp_val *rows = spv_list(), *document;
	const char *active;

	manifest = standard_store_verify_corpus(self->store, self->standard_id, self->revision,
						false);

	if (!manifest)
		return NULL;

	active = manifest->corpus_manifest_sha256;

	if (!sp_streq(active, spv_as_str(spv_get(self->document, "corpus_manifest_sha256"))))
		return static_cast<const char*>(sp_raise(&StandardReviewError,
				"active canonical corpus changed during review; refusing to save"));

	for (size_t i = 0; i < spv_len(self->rows); i++) {
		sp_val *value = spv_copy(spv_at(self->rows, (int64_t)i));

		/* A stored path is not evidence, and must never be read back. */

		spv_del(value, "inspect_path");
		rename_automated(value);

		if (!spv_has(value, "human_verdict"))
			spv_set(value, "human_verdict", NULL);

		if (!spv_has(value, "review_status"))
			spv_set_str(value, "review_status", STANDARD_REVIEW_UNREVIEWED);

		spv_append(rows, value);
	}

	document = spv_copy(self->document);
	spv_set_int(document, "schema_version", STANDARD_REVIEW_REVIEW_SCHEMA_VERSION);
	spv_set_str(document, "report_kind", STANDARD_REVIEW_REVIEW_REPORT_KIND);
	spv_set_str(document, "corpus_manifest_sha256", active);
	spv_set(document, "human_review", spv_dict_of(
		"reviewer", spv_str(self->reviewer),
		"updated_at", spv_str(now()),
		"summary", standard_review_summary(self),
		"complete", spv_bool(standard_review_is_complete(self)),
		"approval_state", spv_str(standard_review_approval_state(self)), NULL));
	spv_set(document, "rows", rows);
	self->document = document;

	if (write_canonical(self->path, document) < 0)
		return NULL;

	return self->path;
}

/**
 * @brief Writes an optional text as its literal.
 *
 * @param s  Text; NULL is None.
 * @return The quoted text, or "None".
 */

static char *repr_opt(const char *s)
{
	return s ? sp_repr(s) : sp_strdup("None");
}

/**
 * @brief Gives a text, or a dash when there is none.
 *
 * @param s  Text; NULL or "" shows as "-".
 * @return The text to show.
 */

static const char *or_dash(const char *s)
{
	return sp_empty(s) ? "-" : s;
}

/**
 * @brief Shows one row with its excerpt and neighbours.
 *
 * @param review    The review.
 * @param position  Row position.
 * @param offset    Index of the row among those walked.
 * @param total     Number of rows walked.
 * @param out       Stream to write to.
 * @return 0, or -1 with a pending error.
 */

static int render(struct standard_review *review, int64_t position, int64_t offset,
		  int64_t total, FILE *out)
{
	struct review_item *item = item_at(review, position);
	char *rule = sp_repeat("=", 72), *thin = sp_repeat("-", 72), *excerpt;
	struct sp_vec *context;

	if (!item)
		return -1;

	fprintf(out, "\n%s\n", rule);
	fprintf(out, "  %lld / %lld   row %lld of %zu   [%s]\n", (long long)offset + 1,
		(long long)total, (long long)position + 1, standard_review_items(review)->len,
		item->stratum);
	fprintf(out, "%s\n", rule);
	fprintf(out, "  page %lld    section %s    %s / %s\n", (long long)item->page,
		repr_opt(item->section), item->content_type, item->layout_kind);
	fprintf(out, "  source        %s\n", item->source_id);

	if (!sp_empty(item->previous_source_id))
		fprintf(out, "  previous      %s (section %s)\n", item->previous_source_id,
			repr_opt(item->previous_section));
	else if (item->previous_section)
		fprintf(out, "  previous section %s\n", repr_opt(item->previous_section));

	for (size_t i = 0; i < item->warnings->len; i++)
		fprintf(out, "  warning       %s\n", item->warnings->items[i]);

	fprintf(out, "  automated     %s%s\n", or_dash(item->automated_verdict),
		sp_empty(item->automated_note) ? ""
					       : sp_cat(" -- ", item->automated_note, NULL));

	/*
	 * A reviewed row lacking its reviewer or time (a hand-edited file) shows
	 * "None" for the missing part instead of stopping the review.
	 */

	fprintf(out, "  human         %s%s\n",
		sp_or(item->human_verdict, STANDARD_REVIEW_UNREVIEWED),
		review_item_reviewed(item)
			? sp_fmt(" by %s at %s", sp_or(item->reviewed_by, "None"),
				 sp_or(item->reviewed_at, "None"))
			: "");
	fprintf(out, "%s\n", thin);
	context = standard_review_context(review, position, STANDARD_REVIEW_CONTEXT_UNITS,
					  STANDARD_REVIEW_CONTEXT_CHARS);

	if (!context)
		return -1;

	for (size_t i = 0; i < context->len; i++) {
		struct standard_review_context_entry *entry = static_cast<struct standard_review_context_entry*>(context->items[i]);

		if (sp_streq(entry->where, "before"))
			fprintf(out, "  ...%s\n\n", entry->text);
	}

	excerpt = standard_review_excerpt(review, position, STANDARD_REVIEW_EXCERPT_CHARS);

	if (!excerpt)
		return -1;

	fprintf(out, "  %s\n", excerpt);

	for (size_t i = 0; i < context->len; i++) {
		struct standard_review_context_entry *entry = static_cast<struct standard_review_context_entry*>(context->items[i]);

		if (sp_streq(entry->where, "after"))
			fprintf(out, "\n  %s...\n", entry->text);
	}

	fprintf(out, "%s\n", thin);

	return 0;
}

/**
 * @brief Writes the counts by status and the state of the approval gate.
 *
 * @param review   The review.
 * @param out      Stream to write to.
 * @param heading  First line of the summary.
 */

static void write_summary(struct standard_review *review, FILE *out, const char *heading)
{
	const struct sp_strv *verdicts = standard_review_human_verdicts();
	sp_val *counts = standard_review_summary(review);
	struct sp_strv *keys = sp_strv_of("TOTAL", STANDARD_REVIEW_UNREVIEWED, NULL);

	sp_strv_extend(keys, verdicts);
	fprintf(out, "\n%s\n", heading);

	for (size_t i = 0; i < keys->len; i++)
		fprintf(out, "  %s %lld\n", sp_ljust(keys->items[i], 20, ' '),
			(long long)spv_get_int(counts, keys->items[i], 0));

	if (!standard_review_is_complete(review))
		return;

	if (spv_len(standard_review_blocking(review))) {
		sp_val *blocking = standard_review_blocking(review);
		struct sp_strv *detail = sp_strv_new();
		const char *key;
		sp_val *value;

		SPV_DICT_FOREACH(blocking, key, value)
			sp_strv_push(detail, sp_fmt("%s=%lld", key,
						    (long long)spv_as_int(value, 0)));

		fprintf(out, "\nHUMAN REVIEW COMPLETE\nREVIEW COMPLETE -- approval blocked by "
			"review findings (%s)\n", sp_join(", ", detail));
	} else {
		fprintf(out, "\nHUMAN REVIEW COMPLETE\nREVIEW COMPLETE -- eligible for operator "
			"approval\n  next: /standard approve %s %s\n", review->standard_id,
			review->revision);
	}
}

/**
 * @brief Reads one line from a stream.
 *
 * @param in  Stream to read.
 * @return The line with its newline; NULL at end of input.
 */

static char *read_line(FILE *in)
{
	char *line = NULL;
	size_t cap = 0;
	ssize_t len = getline(&line, &cap, in);
	char *copy;

	if (len < 0) {
		free(line);

		return NULL;
	}

	copy = sp_strndup(line, (size_t)len);
	free(line);

	return copy;
}

/**
 * @brief Drives the terminal review loop, then saves.
 *
 * Shows each selected row with its excerpt and neighbours, reads one key per
 * line (verdict, skip, clear, back, quit, help) and stops at end of input.
 *
 * @param review     The review.
 * @param positions  List of int row positions to walk.
 * @param in         Where keys are read; NULL for the standard input.
 * @param out        Where the review is rendered; NULL for the standard
 *                   output.
 * @return The number of verdicts recorded; -1 with a pending error on
 *         failure.
 * @exception StandardReviewError when the review cannot be saved.
 * @exception StandardStoreError when a unit cannot be read.
 */

int64_t standard_review_run_review(struct standard_review *review, const sp_val *positions,
				   FILE *in, FILE *out)
{
	int64_t offset, recorded = 0, total = (int64_t)spv_len(positions);

	in = in ? in : stdin;
	out = out ? out : stdout;

	if (!total) {
		fputs("No items match the selected filter.\n", out);

		return 0;
	}

	write_summary(review, out, "REVIEW SUMMARY");
	fprintf(out, "\nReviewing as %s. Press ? for help.\n", review->reviewer);
	offset = standard_review_resume_at(review, positions);

	while (offset >= 0 && offset < total) {
		int64_t position = spv_as_int(spv_at(positions, offset), 0);
		const char *verdict = NULL;
		char *line, *key;

		if (render(review, position, offset, total, out) < 0)
			return -1;

		fputs("  [p]ass [w]arning [f]ail [n]eeds-followup [s]kip [b]ack [q]uit ? > ", out);
		fflush(out);
		line = read_line(in);

		if (!line)
			break;

		key = sp_lower(sp_strip(line));

		for (size_t i = 0; i < SP_ARRAY_LEN(verdict_keys); i++) {
			if (sp_streq(key, verdict_keys[i][0]))
				verdict = verdict_keys[i][1];
		}

		if (verdict) {
			if (!standard_review_record(review, position, verdict))
				return -1;

			recorded++;
			offset++;
		} else if (sp_streq(key, "u")) {
			if (!standard_review_clear(review, position))
				return -1;
		} else if (sp_streq(key, "s") || sp_streq(key, "j") || !*key) {
			offset++;
		} else if (sp_streq(key, "b")) {
			offset = offset > 1 ? offset - 1 : 0;
		} else if (sp_streq(key, "q")) {
			break;
		} else if (sp_streq(key, "?")) {
			fputs(help_text, out);
		} else {
			fprintf(out, "  unknown key %s; press ? for help\n", sp_repr(key));
		}
	}

	if (!standard_review_save(review))
		return -1;

	write_summary(review, out, "REVIEW SUMMARY");
	fprintf(out, "\nSaved to %s\n", review->path);

	return recorded;
}

/**
 * @brief Runs the review program on explicit streams.
 *
 * Options: `--standard` and `--revision` (required), `--root`, `--reviewer`,
 * `--only-unreviewed`, `--only-warning`, `--stratum`, `--summary` and
 * `--build-sample`.
 *
 * @param argv  The arguments, program name excluded.
 * @param in    Where keys are read; NULL for the standard input.
 * @param out   Where everything is written; NULL for the standard output.
 * @return 0 on success; 2 when the review is unavailable, the stratum is
 *         unknown or the arguments are wrong.
 */

int standard_review_main_io(const struct sp_strv *argv, FILE *in, FILE *out)
{
	struct sp_args_parser_opt popt = {
		.prog = "standard_review",
		.description = "Operator-only human review of a standard's extraction review file.",
	};
	struct sp_args *parser = sp_args_new(&popt);
	struct standard_store *store;
	struct standard_review *review = NULL;
	const char *root, *stratum;
	sp_val *options, *positions;

	sp_args_add(parser, "--standard", SP_TEMP(struct sp_args_opt, { .required = true }));
	sp_args_add(parser, "--revision", SP_TEMP(struct sp_args_opt, { .required = true }));
	sp_args_add(parser, "--root", SP_TEMP(struct sp_args_opt, {
		.help = "standards store root (default: $SPEAR_STATE_DIR/standards)" }));
	sp_args_add(parser, "--reviewer", NULL);
	sp_args_add(parser, "--only-unreviewed", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE }));
	sp_args_add(parser, "--only-warning", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE }));
	sp_args_add(parser, "--stratum", NULL);
	sp_args_add(parser, "--summary", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "print the summary and exit without reviewing" }));
	sp_args_add(parser, "--build-sample", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "write a fresh stratified sample, archiving any existing review beside "
			"it, then exit" }));
	options = sp_args_parse(parser, argv);

	if (!options)
		return sp_args_exit_code();

	out = out ? out : stdout;
	root = sp_args_get_str(options, "root");

	if (sp_empty(root))
		root = state_paths_standards_root();

	store = standard_store_new(root);

	if (store && spv_truthy(sp_args_get(options, "build_sample"))) {
		const char *archived = NULL;
		const char *target = standard_review_write_review_sample(
			store, sp_args_get_str(options, "standard"),
			sp_args_get_str(options, "revision"),
			STANDARD_REVIEW_DEFAULT_SAMPLE_PER_STRATUM, &archived);

		if (target) {
			fprintf(out, "wrote %s\n", target);

			if (archived)
				fprintf(out, "previous review archived to %s\n", archived);
			else
				fputs("no previous review to archive\n", out);

			return 0;
		}
	}

	if (store && !sp_err())
		review = standard_review_load(store, sp_args_get_str(options, "standard"),
					      sp_args_get_str(options, "revision"), NULL,
					      sp_args_get_str(options, "reviewer"));

	if (!review) {
		if (sp_err_is(&StandardReviewError) || sp_err_is(&StandardStoreError) ||
		    sp_err_is(&FileNotFoundError)) {
			fprintf(out, "review unavailable: %s\n", sp_err_msg());
			sp_err_clear();

			return 2;
		}

		fprintf(stderr, "%s\n", sp_err_format());
		sp_err_clear();

		return 1;
	}

	stratum = sp_args_get_str(options, "stratum");

	if (stratum && !sp_strv_contains(standard_review_strata(review), stratum)) {
		fprintf(out, "unknown stratum %s; available: %s\n", sp_repr(stratum),
			sp_join(", ", standard_review_strata(review)));

		return 2;
	}

	if (spv_truthy(sp_args_get(options, "summary"))) {
		write_summary(review, out, "REVIEW SUMMARY");

		return 0;
	}

	positions = standard_review_select(
		review, spv_truthy(sp_args_get(options, "only_unreviewed")),
		spv_truthy(sp_args_get(options, "only_warning")), stratum);

	if (standard_review_run_review(review, positions, in, out) < 0) {
		fprintf(stderr, "%s\n", sp_err_format());
		sp_err_clear();

		return 1;
	}

	return 0;
}

/**
 * @brief Entry point of the `standard_review` program.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit code of standard_review_main_io().
 */

int standard_review_main(int argc, char **argv)
{
	return standard_review_main_io(sp_strv_from_argv(argc - 1, argv + 1), NULL, NULL);
}

