/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Operator-only review of derived table geometry.
 *
 * Walks the table candidates, shows each as a text grid with its warnings
 * and sources, and records a human verdict beside the structures, never
 * over them.
 */

#include <stdlib.h>

#include <client/standard/standard_structure_review.h>

#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_time.h>
#include <client/standard/standard_commands.h>
#include <client/standard/standard_prose_range.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_semantic.h>
#include <client/standard/standard_stated_range.h>
#include <client/standard/standard_store.h>
#include <client/standard/standard_structure.h>
#include <client/standard/standard_structure_store.h>
#include <client/standard/standard_word_association.h>
#include <client/state/state_paths.h>

#define MAX_CELL_CHARS 22
#define MAX_GRID_ROWS 14

/* A row of real bit fields covers most of the ruler between its fields. */

#define RULER_TILING_SHARE 0.6

/*
 * A ruler this short is usually a fragment of a longer one, and mapping a
 * label onto a fragment gives bit numbers that mean nothing.
 */

#define MIN_TRUSTED_RULER 8

/* One wide centred label is not a tiled row; a bit-field row has several fields. */

#define MIN_TILING_FIELDS 2

#define STRUCTURAL_LABEL "^\\d+\\s+\\w+s?$"

/*
 * A label that says how many words it occupies describes a word of a
 * packet, not a run of bits inside one.
 */

#define WORD_DESCRIPTOR "\\(\\s*\\d+\\s+Words?\\b"
#define RESERVED_LABEL "^reserved\\b"

static const char *const verdict_keys[][2] = {
	{ "p", "PASS" }, { "w", "ACCEPTABLE_WARNING" }, { "f", "FAIL" }, { "n", "NEEDS_FOLLOWUP" },
};

static const char *const help_text =
	"\n"
	"  p  PASS                 w  ACCEPTABLE_WARNING\n"
	"  f  FAIL                 n  NEEDS_FOLLOWUP\n"
	"  s  skip                 u  clear this verdict\n"
	"  b  previous             v  write an SVG of this table's geometry\n"
	"  q  save and quit        ?  this help\n";

/**
 * @brief Gives the verdicts a human may record.
 *
 * @return "PASS", "ACCEPTABLE_WARNING", "FAIL" and "NEEDS_FOLLOWUP", in that
 *         order; it must not be modified.
 */

const struct sp_strv *standard_structure_review_human_verdicts(void)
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

const struct sp_strv *standard_structure_review_blocking_verdicts(void)
{
	static struct sp_strv *verdicts;

	if (!verdicts)
		verdicts = sp_strv_of("FAIL", "NEEDS_FOLLOWUP", NULL);

	return verdicts;
}

/**
 * @brief Gives the aspects judged independently of the single verdict.
 *
 * A table can be a correct region with wrong columns, or have right columns
 * with provenance that is not good enough.
 *
 * @return "geometry_correct", "row_structure_correct",
 *         "column_structure_correct", "provenance_sufficient" and
 *         "bitfield_candidate_correct"; it must not be modified.
 */

const struct sp_strv *standard_structure_review_review_dimensions(void)
{
	static struct sp_strv *dimensions;

	if (!dimensions)
		dimensions = sp_strv_of("geometry_correct", "row_structure_correct",
					"column_structure_correct", "provenance_sufficient",
					"bitfield_candidate_correct", NULL);

	return dimensions;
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
 * @brief Gives the operator identity verdicts are recorded under.
 *
 * @return SPEAR_OPERATOR, else USER, each stripped and when not blank; else
 *         "operator".
 */

const char *standard_structure_review_default_reviewer(void)
{
	const char *names[] = { "SPEAR_OPERATOR", "USER" };

	for (size_t i = 0; i < SP_ARRAY_LEN(names); i++) {
		const char *value = sp_env_get(names[i], NULL);

		if (value && *sp_strip(value))
			return sp_strip(value);
	}

	return "operator";
}

/**
 * @brief Gives a joined list, or "none" when it is empty.
 *
 * @param text  The joined list.
 * @return text, or "none".
 */

static const char *or_none(const char *text)
{
	return *text ? text : "none";
}

/**
 * @brief Tells whether a table's warnings name one warning.
 *
 * @param table    Table dict.
 * @param warning  Warning to look for.
 * @return true when "warnings" holds it.
 */

static bool has_warning(const sp_val *table, const char *warning)
{
	return spv_contains_str(spv_get(table, "warnings"), warning);
}

/**
 * @brief Tells whether a table belongs to one sampling stratum.
 *
 * @param stratum  Index of the stratum, in sampling order.
 * @param t        Table dict.
 * @return true when the table is in it.
 */

static bool in_stratum(size_t stratum, const sp_val *t)
{
	int64_t rows = spv_get_int(t, "row_count", 0);

	switch (stratum) {
	case 0:
		return spv_truthy(spv_get(t, "_bitfield"));
	case 1:
		return spv_truthy(spv_get(t, "continuation_ids"));
	case 2:
		return !spv_truthy(spv_get(t, "caption_source_ids"));
	case 3:
		return rows >= 12;
	case 4:
		return rows <= 4 && !spv_truthy(spv_get(t, "warnings"));
	case 5:
		return spv_get_int(t, "column_count", 0) >= 5;
	case 6:
		return has_warning(t, "irregular_rows");
	case 7:
		return has_warning(t, "unstable_columns");
	case 8:
		return has_warning(t, "ambiguous_cell_span");
	case 9:
		return has_warning(t, "missing_header");
	case 10:
		return has_warning(t, "source_mapping_partial");
	case 11:
		return !spv_truthy(spv_get(t, "warnings"));
	}

	return false;
}

/**
 * @brief Picks a stratified spread of candidates, not the first N of page one.
 *
 * The strata are tried in a fixed order (bitfield-like, multi-page, no
 * caption, large, simple, wide, each geometry warning, clean); a table
 * already taken by one stratum is not taken again.
 *
 * @param tables       List of table dicts, as a review holds them.
 * @param per_stratum  Tables per stratum, at most
 *                     (STANDARD_STRUCTURE_REVIEW_SAMPLE_PER_STRATUM by
 *                     default).
 * @return The chosen table ids, in the order they were taken; NULL with a
 *         pending error on failure.
 * @exception KeyError when a table has no "table_id".
 */

struct sp_strv *standard_structure_review_sample_tables(const sp_val *tables,
							int64_t per_stratum)
{
	struct sp_strv *chosen = sp_strv_new();

	for (size_t s = 0; s < 12; s++) {
		int64_t taken = 0;

		for (size_t i = 0; i < spv_len(tables); i++) {
			sp_val *table = spv_at(tables, (int64_t)i);
			const char *table_id;

			if (taken >= per_stratum)
				break;

			if (!spv_has(table, "table_id"))
				return static_cast<struct sp_strv*>(sp_raise(&KeyError, "'table_id'"));

			table_id = text_of(spv_get(table, "table_id"));

			if (sp_strv_contains(chosen, table_id) || !in_stratum(s, table))
				continue;

			sp_strv_push(chosen, table_id);
			taken++;
		}
	}

	return chosen;
}

/**
 * @brief Reads the verdicts recorded beside the structures.
 *
 * @param self  The review.
 * @return Dict of verdict rows keyed by table id; NULL with a pending error.
 * @exception StandardStructureError when they belong to other structures.
 */

static sp_val *load_verdicts(struct standard_structure_review *self)
{
	sp_val *raw, *rows, *verdicts = spv_dict();
	char *text;

	if (!sp_fs_is_file(self->path) || sp_fs_is_link(self->path))
		return verdicts;

	text = sp_fs_read_text(self->path);

	if (!text)
		return NULL;

	raw = sp_json_loads(text);

	if (sp_err())
		return NULL;

	if (!sp_streq(spv_as_str(spv_get(raw, "structure_fingerprint")),
		      self->manifest->structure_fingerprint))
		return static_cast<sp_val*>(sp_raise(&StandardStructureError,
				"the recorded review belongs to different structures"));

	rows = spv_get(raw, "rows");

	for (size_t i = 0; i < spv_len(rows); i++) {
		sp_val *row = spv_at(rows, (int64_t)i);

		if (!spv_has(row, "table_id"))
			return static_cast<sp_val*>(sp_raise(&KeyError, "'table_id'"));

		spv_set(verdicts, text_of(spv_get(row, "table_id")), row);
	}

	return verdicts;
}

/**
 * @brief Loads the structures of one revision and the verdicts beside them.
 *
 * @param store        Store holding the standard.
 * @param standard_id  Identifier of the stored standard.
 * @param revision     Its revision.
 * @param reviewer     Who records the verdicts; NULL or "" takes
 *                     standard_structure_review_default_reviewer().
 * @return The review; NULL with a pending error on failure.
 * @exception StandardStructureError when the structures are missing, stale
 *            or malformed, or the recorded review belongs to other
 *            structures.
 * @exception StandardStoreError when the corpus does not verify.
 * @exception FileNotFoundError when the revision is not in the store.
 */

struct standard_structure_review *standard_structure_review_new(struct standard_store *store,
								const char *standard_id,
								const char *revision,
								const char *reviewer)
{
	struct standard_structure_review *self = SP_NEW(struct standard_structure_review);
	sp_val *payload = NULL, *bitfields;
	char *directory;

	self->store = store;
	self->standard_id = standard_id;
	self->revision = revision;
	self->reviewer = sp_empty(reviewer) ? standard_structure_review_default_reviewer()
					    : reviewer;
	self->structures_store = standard_structure_store_new(store);

	if (standard_structure_store_load(self->structures_store, standard_id, revision,
					  &self->manifest, &payload) < 0)
		return NULL;

	if (!spv_has(payload, "tables"))
		return static_cast<struct standard_structure_review*>(sp_raise(&KeyError, "'tables'"));

	self->tables = spv_copy(spv_get(payload, "tables"));
	self->bitfields = spv_dict();
	bitfields = spv_get(payload, "bitfields");

	for (size_t i = 0; i < spv_len(bitfields); i++) {
		sp_val *item = spv_at(bitfields, (int64_t)i);

		spv_set(self->bitfields, text_of(spv_get(item, "table_id")), item);
	}

	for (size_t i = 0; i < spv_len(self->tables); i++) {
		sp_val *table = spv_at(self->tables, (int64_t)i);

		spv_set_bool(table, "_bitfield",
			     spv_has(self->bitfields, text_of(spv_get(table, "table_id"))));
	}

	directory = standard_structure_store_directory(self->structures_store, standard_id,
						       revision, false);

	if (!directory)
		return NULL;

	self->path = sp_path_join(directory, STANDARD_STRUCTURE_REVIEW_REVIEW_FILE, NULL);
	self->verdicts = load_verdicts(self);

	if (!self->verdicts)
		return NULL;

	self->layout = NULL;
	self->links = sp_map_new();
	self->structures = NULL;

	return self;
}

/**
 * @brief Looks the normative links of one table up, failing as the caller sees fit.
 *
 * @param self      The review.
 * @param table_id  Table the diagram is.
 * @return Map of links keyed by target cell id; NULL with a pending error.
 */

static struct sp_map *lookup_links(struct standard_structure_review *self, const char *table_id)
{
	struct standard_bitfield_candidate *candidate = NULL;
	struct standard_table_candidate *table = NULL;
	struct standard_structure_set *structures;
	struct sp_vec *units;

	if (!self->structures) {
		self->structures = standard_commands_load_structure_set(self->store,
									 self->standard_id,
									 self->revision);

		if (!self->structures)
			return NULL;
	}

	structures = self->structures->structures;

	for (size_t i = 0; !candidate && i < structures->bitfields->len; i++) {
		struct standard_bitfield_candidate *item = static_cast<struct standard_bitfield_candidate*>(structures->bitfields->items[i]);

		if (sp_streq(item->table_id, table_id))
			candidate = item;
	}

	for (size_t i = 0; !table && i < structures->tables->len; i++) {
		struct standard_table_candidate *item = static_cast<struct standard_table_candidate*>(structures->tables->items[i]);

		if (sp_streq(item->table_id, table_id))
			table = item;
	}

	if (!candidate || !table)
		return sp_map_new();

	units = standard_store_load_units(self->store, self->standard_id, self->revision);

	if (!units)
		return NULL;

	return standard_semantic_normative_links_for(candidate, table, units,
						     self->structures->layout,
						     STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH);
}

/**
 * @brief Gives the rules that position a field a diagram names but never places.
 *
 * Advisory only: when the geometry cannot be re-derived or the rules cannot
 * be read, there are simply no links, so a panel still renders.
 *
 * @param self      The review.
 * @param table_id  Table the diagram is.
 * @return Map of `struct standard_normative_range_link *` keyed by the cell
 *         id each rule positions; empty when there are none. Never fails.
 */

struct sp_map *standard_structure_review_normative_links(struct standard_structure_review *self,
							  const char *table_id)
{
	struct sp_map *found;

	if (sp_map_has(self->links, table_id))
		return static_cast<struct sp_map*>(sp_map_get(self->links, table_id));

	found = lookup_links(self, table_id);

	/* Advisory only: a panel must still render without the links. */

	if (!found) {
		sp_err_clear();
		found = sp_map_new();
	}

	sp_map_set(self->links, table_id, found);

	return found;
}

/**
 * @brief Gives the pinned layout artifact, read once, for raw word geometry.
 *
 * @param self  The review.
 * @return The parsed `layout.json`; NULL when the revision has none or it is
 *         a symlink, and NULL with a pending error on failure (test
 *         sp_err()).
 * @exception JSONDecodeError when the artifact is not JSON.
 */

sp_val *standard_structure_review_layout(struct standard_structure_review *self)
{
	if (!self->layout) {
		char *directory = standard_store_revision_dir(self->store, self->standard_id,
							      self->revision, false);
		char *path, *text;

		if (!directory)
			return NULL;

		path = sp_path_join(directory, "layout.json", NULL);

		if (!sp_fs_is_file(path) || sp_fs_is_link(path))
			return NULL;

		text = sp_fs_read_text(path);

		if (!text)
			return NULL;

		self->layout = sp_json_loads(text);
	}

	return self->layout;
}

/**
 * @brief Tells whether a table has a semantic cell without any source.
 *
 * @param table  Table dict.
 * @return true when some cell is semantic and cites nothing.
 */

static bool unsourced_semantic_cell(const sp_val *table)
{
	sp_val *rows = spv_get(table, "rows");

	for (size_t r = 0; r < spv_len(rows); r++) {
		sp_val *cells = spv_get(spv_at(rows, (int64_t)r), "cells");

		for (size_t c = 0; c < spv_len(cells); c++) {
			sp_val *cell = spv_at(cells, (int64_t)c);

			if (spv_truthy(spv_get(cell, "semantic")) &&
			    !spv_truthy(spv_get(cell, "source_ids")))
				return true;
		}
	}

	return false;
}

/**
 * @brief Gives the verdict recorded for a table.
 *
 * @param self      The review.
 * @param table_id  Table.
 * @return The recorded verdict as text, or STANDARD_STRUCTURE_REVIEW_UNREVIEWED.
 */

static const char *verdict_of(struct standard_structure_review *self, const char *table_id)
{
	sp_val *row = spv_get(self->verdicts, table_id);

	if (!spv_has(row, "verdict"))
		return STANDARD_STRUCTURE_REVIEW_UNREVIEWED;

	return text_of(spv_get(row, "verdict"));
}

/**
 * @brief Selects the tables to walk.
 *
 * @param self  The review.
 * @param opts  Which tables to keep; NULL keeps every table.
 * @return The table ids, in the order of the structures; NULL with a pending
 *         error on failure.
 * @exception KeyError when a table lacks a field a filter reads.
 */

struct sp_strv *
standard_structure_review_selection(struct standard_structure_review *self,
				    const struct standard_structure_review_selection_opts *opts)
{
	static const struct standard_structure_review_selection_opts none = { 0 };
	struct sp_strv *ids, *kept;

	if (!opts)
		opts = &none;

	if (opts->sample) {
		ids = standard_structure_review_sample_tables(
			self->tables, STANDARD_STRUCTURE_REVIEW_SAMPLE_PER_STRATUM);

		if (!ids)
			return NULL;
	} else {
		ids = sp_strv_new();

		for (size_t i = 0; i < spv_len(self->tables); i++)
			sp_strv_push(ids, text_of(spv_get(spv_at(self->tables, (int64_t)i),
							 "table_id")));
	}

	kept = sp_strv_new();

	for (size_t i = 0; i < ids->len; i++) {
		sp_val *table = standard_structure_review_table(self, ids->items[i]);

		if (!table)
			return NULL;

		if (opts->bitfields && !spv_truthy(spv_get(table, "_bitfield")))
			continue;

		if (opts->provenance_sufficient && unsourced_semantic_cell(table))
			continue;

		if (opts->page) {
			int64_t page = spv_as_int(opts->page, 0);

			if (!(spv_get_int(table, "page_start", 0) <= page &&
			      page <= spv_get_int(table, "page_end", 0)))
				continue;
		}

		if (opts->only_unreviewed &&
		    !sp_streq(verdict_of(self, ids->items[i]),
			      STANDARD_STRUCTURE_REVIEW_UNREVIEWED))
			continue;

		sp_strv_push(kept, ids->items[i]);
	}

	return kept;
}

/**
 * @brief Gives one table candidate.
 *
 * @param self      The review.
 * @param table_id  Its identifier.
 * @return The table dict; NULL with a pending error on failure.
 * @exception StandardStructureError when no table has that identifier.
 */

sp_val *standard_structure_review_table(struct standard_structure_review *self,
					const char *table_id)
{
	for (size_t i = 0; i < spv_len(self->tables); i++) {
		sp_val *table = spv_at(self->tables, (int64_t)i);

		if (sp_streq(spv_as_str(spv_get(table, "table_id")), table_id))
			return table;
	}

	return static_cast<sp_val*>(sp_raise(&StandardStructureError, "unknown table %s", table_id));
}

/**
 * @brief Finds where to resume: the first table still awaiting a verdict.
 *
 * @param self  The review.
 * @param ids   Table ids, as standard_structure_review_selection() gives.
 * @return Offset into `ids` of the first unreviewed table; 0 when every one
 *         is reviewed.
 */

int64_t standard_structure_review_resume_at(struct standard_structure_review *self,
					    const struct sp_strv *ids)
{
	for (size_t offset = 0; offset < ids->len; offset++) {
		if (sp_streq(verdict_of(self, ids->items[offset]),
			     STANDARD_STRUCTURE_REVIEW_UNREVIEWED))
			return (int64_t)offset;
	}

	return 0;
}

/**
 * @brief Records a verdict beside, never over, the automated status.
 *
 * The automated geometry status and warnings are kept in the row as they
 * were; a dimension that is not given is recorded as "UNKNOWN".
 *
 * @param self        The review.
 * @param table_id    Table judged.
 * @param verdict     One of standard_structure_review_human_verdicts().
 * @param dimensions  Dict of str judgements keyed by review dimension; NULL
 *                    for none.
 * @return 0, or -1 with a pending error.
 * @exception StandardStructureError when the verdict, a dimension or the
 *            table is unknown.
 */

int standard_structure_review_record(struct standard_structure_review *self,
				     const char *table_id, const char *verdict,
				     const sp_val *dimensions)
{
	const struct sp_strv *names = standard_structure_review_review_dimensions();
	struct sp_strv *unknown = sp_strv_new();
	struct sp_strv *given = spv_keys(dimensions);
	sp_val *table, *row, *warnings;

	if (!sp_strv_contains(standard_structure_review_human_verdicts(), verdict))
		return SP_RAISE_INT(&StandardStructureError, "unknown verdict %s", verdict);

	for (size_t i = 0; i < given->len; i++) {
		const char *key = given->items[i];

		if (!sp_strv_contains(names, key))
			sp_strv_push(unknown, key);
	}

	if (unknown->len)
		return SP_RAISE_INT(&StandardStructureError, "unknown review dimension %s",
				    spv_repr(spv_from_strv(sp_strv_sorted(unknown))));

	table = standard_structure_review_table(self, table_id);

	if (!table)
		return -1;

	if (!spv_has(table, "geometry_status"))
		return SP_RAISE_INT(&KeyError, "'geometry_status'");

	/* The automated status is evidence and is kept as it was. */

	warnings = spv_get(table, "warnings");
	row = spv_dict_of("table_id", spv_str(table_id), "verdict", spv_str(verdict),
			  "geometry_status", spv_get(table, "geometry_status"),
			  "warnings", spv_is_list(warnings) ? spv_copy(warnings) : spv_list(),
			  "reviewed_at", spv_str(now()), "reviewed_by", spv_str(self->reviewer),
			  NULL);

	for (size_t i = 0; i < names->len; i++)
		spv_set(row, names->items[i], spv_has(dimensions, names->items[i])
						      ? spv_get(dimensions, names->items[i])
						      : spv_str("UNKNOWN"));

	spv_set(self->verdicts, table_id, row);

	return 0;
}

/**
 * @brief Forgets the verdict of one table.
 *
 * @param self      The review.
 * @param table_id  Table to clear; one without a verdict is left alone.
 */

void standard_structure_review_clear(struct standard_structure_review *self,
				     const char *table_id)
{
	spv_del(self->verdicts, table_id);
}

/**
 * @brief Counts the tables by verdict.
 *
 * @param self  The review.
 * @return Dict of ints keyed "TOTAL", "UNREVIEWED" and each human verdict,
 *         in that order.
 */

sp_val *standard_structure_review_summary(struct standard_structure_review *self)
{
	const struct sp_strv *verdicts = standard_structure_review_human_verdicts();
	sp_val *counts = spv_dict_of("TOTAL", spv_int((int64_t)spv_len(self->tables)),
				     STANDARD_STRUCTURE_REVIEW_UNREVIEWED, spv_int(0), NULL);

	for (size_t i = 0; i < verdicts->len; i++)
		spv_set_int(counts, verdicts->items[i], 0);

	for (size_t i = 0; i < spv_len(self->tables); i++) {
		const char *table_id = text_of(spv_get(spv_at(self->tables, (int64_t)i),
						      "table_id"));
		sp_val *verdict = spv_get(spv_get(self->verdicts, table_id), "verdict");
		const char *key = STANDARD_STRUCTURE_REVIEW_UNREVIEWED;

		if (spv_is_str(verdict) && sp_strv_contains(verdicts, spv_as_str(verdict)))
			key = spv_as_str(verdict);

		spv_set_int(counts, key, spv_get_int(counts, key, 0) + 1);
	}

	return counts;
}

/**
 * @brief Writes a value in canonical form through the structure store.
 *
 * @param path   File to write.
 * @param value  Value to write.
 * @return 0, or -1 with a pending error.
 */

static int write_canonical(const char *path, const sp_val *value)
{
	struct sp_bytes bytes = standard_schema_canonical_json(value);

	if (!bytes.data)
		return -1;

	return standard_structure_store_atomic_write(path, bytes.data, bytes.len);
}

/**
 * @brief Writes the verdict file atomically.
 *
 * @param self  The review.
 * @return Path of the file written; NULL with a pending error on failure.
 * @exception StandardStructureError when the structures changed during the
 *            review, or the file to replace is a symlink.
 * @exception OSError when the file cannot be written.
 */

const char *standard_structure_review_save(struct standard_structure_review *self)
{
	struct standard_structure_manifest *current = NULL;
	struct sp_strv *keys;
	sp_val *rows = spv_list(), *document;

	if (standard_structure_store_load(self->structures_store, self->standard_id,
					  self->revision, &current, NULL) < 0)
		return NULL;

	if (!sp_streq(current->structure_fingerprint, self->manifest->structure_fingerprint))
		return static_cast<const char*>(sp_raise(&StandardStructureError,
				"structures changed during review; refusing to save"));

	keys = sp_strv_sorted(spv_keys(self->verdicts));

	for (size_t i = 0; i < keys->len; i++)
		spv_append(rows, spv_get(self->verdicts, keys->items[i]));

	document = spv_dict_of(
		"schema_version", spv_int(STANDARD_STRUCTURE_REVIEW_REVIEW_SCHEMA_VERSION),
		"standard_id", spv_str(self->standard_id), "revision", spv_str(self->revision),
		"corpus_fingerprint", spv_str(self->manifest->corpus_fingerprint),
		"layout_fingerprint", spv_str(self->manifest->layout_fingerprint),
		"structure_fingerprint", spv_str(self->manifest->structure_fingerprint),
		"reviewer", spv_str(self->reviewer), "updated_at", spv_str(now()),
		"summary", standard_structure_review_summary(self),
		"rows", rows, NULL);

	if (write_canonical(self->path, document) < 0)
		return NULL;

	return self->path;
}

/**
 * @brief Renders one table as a text grid.
 *
 * Shows the first rows, each cell cut to a fixed width and header
 * candidates marked "H", then how many rows were left out.
 *
 * @param self      The review.
 * @param table_id  Table to render.
 * @return The grid, one row per line; NULL with a pending error on failure.
 * @exception StandardStructureError when no table has that identifier.
 */

char *standard_structure_review_grid_text(struct standard_structure_review *self,
					  const char *table_id)
{
	sp_val *table = standard_structure_review_table(self, table_id), *rows;
	struct sp_strv *lines = sp_strv_new();
	int64_t columns;

	if (!table)
		return NULL;

	columns = spv_get_int(table, "column_count", 0);
	rows = spv_get(table, "rows");

	for (size_t r = 0; r < spv_len(rows) && r < MAX_GRID_ROWS; r++) {
		sp_val *row = spv_at(rows, (int64_t)r);
		sp_val *cells = spv_get(row, "cells");
		struct sp_strv *values = sp_strv_new(), *padded = sp_strv_new();

		for (int64_t c = 0; c < columns; c++)
			sp_strv_push(values, "");

		for (size_t c = 0; c < spv_len(cells); c++) {
			sp_val *cell = spv_at(cells, (int64_t)c);
			int64_t index = spv_get_int(cell, "column_index", -1);

			if (index >= 0 && index < columns)
				values->items[index] = sp_cpslice(text_of(spv_get(cell, "text")), 0,
								  MAX_CELL_CHARS);
		}

		for (size_t c = 0; c < values->len; c++)
			sp_strv_push(padded, sp_ljust(values->items[c], 14, ' '));

		sp_strv_push(lines, sp_fmt("   %s | %s",
					   sp_streq(spv_as_str(spv_get(row, "header_candidate")),
						    "TRUE") ? "H" : " ",
					   sp_join(" | ", padded)));
	}

	if (spv_len(rows) > MAX_GRID_ROWS)
		sp_strv_push(lines, sp_fmt("     ... %zu more rows",
					   spv_len(rows) - MAX_GRID_ROWS));

	return sp_join("\n", lines);
}

/**
 * @brief Reads one coordinate of a box.
 *
 * @param box    List of four numbers.
 * @param index  Coordinate wanted.
 * @return The coordinate.
 */

static double coord(const sp_val *box, int64_t index)
{
	return spv_as_float(spv_at(box, index), 0);
}

/**
 * @brief Writes a local SVG of the inferred geometry, for eyeballing a table.
 *
 * @param self      The review.
 * @param table_id  Table to draw.
 * @return Path of `figures/<table id>.svg` in the structures directory; NULL
 *         with a pending error on failure.
 * @exception StandardStructureError when no table has that identifier, or
 *            the file to replace is a symlink.
 * @exception OSError when the file cannot be written.
 */

const char *standard_structure_review_svg(struct standard_structure_review *self,
					  const char *table_id)
{
	sp_val *table = standard_structure_review_table(self, table_id), *box, *rows;
	struct sp_strv *parts;
	double x0, y0, x1, y1, width, height;
	const int pad = 12;
	char *directory, *target, *text;

	if (!table)
		return NULL;

	box = spv_get(table, "bbox");
	x0 = coord(box, 0);
	y0 = coord(box, 1);
	x1 = coord(box, 2);
	y1 = coord(box, 3);
	width = (x1 - x0) + pad * 2;
	height = (y1 - y0) + pad * 2;
	parts = sp_strv_of(
		sp_fmt("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%.0f\" height=\"%.0f\" "
		       "viewBox=\"0 0 %.0f %.0f\">", width, height, width, height),
		sp_fmt("<rect x=\"%d\" y=\"%d\" width=\"%.1f\" height=\"%.1f\" fill=\"none\" "
		       "stroke=\"#333\" stroke-width=\"1\"/>", pad, pad, x1 - x0, y1 - y0),
		NULL);
	rows = spv_get(table, "rows");

	for (size_t r = 0; r < spv_len(rows); r++) {
		sp_val *row = spv_at(rows, (int64_t)r);
		sp_val *cells = spv_get(row, "cells");
		double ry0 = coord(spv_get(row, "bbox"), 1) - y0 + pad;

		sp_strv_push(parts, sp_fmt("<line x1=\"%d\" y1=\"%.1f\" x2=\"%.0f\" y2=\"%.1f\" "
					   "stroke=\"#c33\" stroke-width=\"0.5\"/>",
					   pad, ry0, width - pad, ry0));

		for (size_t c = 0; c < spv_len(cells); c++) {
			sp_val *cell_box = spv_get(spv_at(cells, (int64_t)c), "bbox");
			double cx0 = coord(cell_box, 0), cy0 = coord(cell_box, 1);
			double cx1 = coord(cell_box, 2), cy1 = coord(cell_box, 3);

			sp_strv_push(parts, sp_fmt(
				"<rect x=\"%.1f\" y=\"%.1f\" width=\"%.1f\" height=\"%.1f\" "
				"fill=\"none\" stroke=\"#39c\" stroke-width=\"0.4\"/>",
				cx0 - x0 + pad, cy0 - y0 + pad, cx1 - cx0 > 1 ? cx1 - cx0 : 1,
				cy1 - cy0 > 1 ? cy1 - cy0 : 1));
		}
	}

	sp_strv_push(parts, "</svg>");
	directory = standard_structure_store_directory(self->structures_store, self->standard_id,
						       self->revision, false);

	if (!directory)
		return NULL;

	target = sp_path_join(directory, "figures", sp_fmt("%s.svg", table_id), NULL);
	text = sp_join("\n", parts);

	if (standard_structure_store_atomic_write(target, (const uint8_t *)text,
						  strlen(text)) < 0)
		return NULL;

	return target;
}

/**
 * @brief Tells whether a label, stripped, matches a pattern from its start.
 *
 * @param pattern  Pattern.
 * @param flags    SP_RE_ flags.
 * @param text     Label.
 * @return true on a match.
 */

static bool label_matches(const char *pattern, int flags, const char *text)
{
	return sp_re_match_p(pattern, flags, sp_strip(text)) != NULL;
}

/**
 * @brief Tells whether a label says it is reserved.
 *
 * @param text  Label.
 * @return true when it starts with "reserved", in any case.
 */

static bool is_reserved(const char *text)
{
	return label_matches(RESERVED_LABEL, SP_RE_I, text);
}

/**
 * @brief Orders ints ascending.
 *
 * @param a    First value.
 * @param b    Second value.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_int(const void *a, const void *b, void *ctx)
{
	int64_t x = spv_as_int(static_cast<const sp_val*>(a), 0), y = spv_as_int(static_cast<const sp_val*>(b), 0);

	return (x > y) - (x < y);
}

/**
 * @brief Says what each field candidate states, what its box measures, and which word.
 *
 * A candidate is a measured span or a cell that states its own bits; the
 * second kind needs no ruler span to name a field.
 *
 * @param review    The review.
 * @param table     Table dict.
 * @param bitfield  Bitfield candidate dict.
 * @param labels    List of int: the ruler labels.
 * @return List of span dicts; NULL with a pending error.
 */

static sp_val *span_evidence(struct standard_structure_review *review, const sp_val *table,
			     const sp_val *bitfield, const sp_val *labels)
{
	struct range_context *context = range_context_new();
	struct sp_map *associations, *links;
	struct sp_set *prose_cells = sp_set_new();
	struct sp_vec *entries;
	sp_val *layout, *words, *spans = spv_list();
	const char *field = span_role_str(SPAN_ROLE_FIELD);
	const char *reserved = span_role_str(SPAN_ROLE_RESERVED);
	const char *unknown_role = span_role_str(SPAN_ROLE_UNKNOWN);
	const char *unknown_source = position_source_str(POSITION_SOURCE_UNKNOWN);

	context->in_bitfield_region = true;
	context->ruler_labels = spv_copy(labels);
	associations = standard_word_association_associate_words(table);

	if (!associations)
		return NULL;

	layout = standard_structure_review_layout(review);

	if (!layout && sp_err())
		return NULL;

	words = standard_word_association_page_words(layout, spv_get_int(table, "page_start", 0));
	links = standard_structure_review_normative_links(review,
							  text_of(spv_get(table, "table_id")));

	for (size_t i = 0; i < links->len; i++)
		sp_set_add(prose_cells, links->entries[i].key);

	entries = standard_word_association_field_candidates(bitfield, table, words, prose_cells,
							     NULL);

	if (!entries)
		return NULL;

	for (size_t e = 0; e < entries->len; e++) {
		struct field_candidate *entry = static_cast<struct field_candidate*>(entries->items[e]);
		struct standard_normative_range_link *link;
		const struct standard_word_association *association;
		struct standard_stated_bit_range *stated = NULL;
		struct sp_vec *ranges, *usable = sp_vec_new();
		sp_val *covered = spv_copy(entry->covered_labels), *ordered, *refused, *word;
		const char *role, *why, *source;
		size_t n_covered = spv_len(covered);
		bool contiguous = true;

		if (!covered)
			covered = spv_list();

		ranges = standard_stated_range_stated_ranges_for_cell(
			entry->text, entry->cell_id, entry->source_ids, entry->provenance, context,
			covered);

		for (size_t i = 0; i < ranges->len; i++) {
			if (standard_stated_bit_range_positional(static_cast<const struct standard_stated_bit_range*>(ranges->items[i])))
				sp_vec_push(usable, ranges->items[i]);
		}

		if (usable->len == 1)
			stated = static_cast<struct standard_stated_bit_range*>(usable->items[0]);

		ordered = spv_copy(covered);
		spv_sort(ordered, by_int, NULL);

		for (size_t i = 1; i < spv_len(ordered); i++) {
			if (spv_as_int(spv_at(ordered, (int64_t)i), 0) -
			    spv_as_int(spv_at(ordered, (int64_t)i - 1), 0) != 1)
				contiguous = false;
		}

		if (stated) {
			/* The document named its own bits: no measurement outranks that. */

			role = is_reserved(entry->text) ? reserved : field;
			why = sp_fmt("the label states bits %lld..%lld",
				     (long long)stated->high_bit, (long long)stated->low_bit);
			source = position_source_str(POSITION_SOURCE_STATED_RANGE);
		} else if (usable->len > 1) {
			role = unknown_role;
			why = "the label states more than one range";
			source = unknown_source;
		} else if (ranges->len) {
			struct standard_stated_bit_range *first = static_cast<struct standard_stated_bit_range*>(ranges->items[0]);

			role = unknown_role;
			why = sp_fmt("stated range refused: %s", sp_join(", ", first->warnings));
			source = unknown_source;
		} else if (!contiguous) {
			role = unknown_role;
			why = "covers a broken label range";
			source = unknown_source;
		} else if (n_covered && n_covered >= spv_len(labels)) {
			role = span_role_str(SPAN_ROLE_IGNORE);
			why = "spans the whole ruler, so it is a band";
			source = unknown_source;
		} else if (label_matches(RESERVED_LABEL, SP_RE_I, entry->text)) {
			role = reserved;
			why = "the visible label says reserved";
			source = position_source_str(POSITION_SOURCE_GEOMETRIC_RULER);
		} else if (label_matches(STRUCTURAL_LABEL, 0, entry->text)) {
			role = span_role_str(SPAN_ROLE_STRUCTURAL_LABEL);
			why = "reads as a count, not a field";
			source = unknown_source;
		} else if (sp_re_search_p(WORD_DESCRIPTOR, SP_RE_I, entry->text)) {
			role = span_role_str(SPAN_ROLE_STRUCTURAL_LABEL);
			why = "names a whole packet word, not a run of bits";
			source = unknown_source;
		} else if (n_covered) {
			role = field;
			why = sp_fmt("covers %zu contiguous labels", n_covered);
			source = position_source_str(POSITION_SOURCE_GEOMETRIC_RULER);
		} else {
			role = unknown_role;
			why = "neither a stated range nor a measurable span";
			source = unknown_source;
		}

		link = static_cast<struct standard_normative_range_link*>(sp_map_get(links, entry->cell_id));

		if (link && !stated) {
			/* The diagram names this field; a numbered rule positions it. */

			role = is_reserved(entry->text) ? reserved : field;
			why = sp_fmt("a normative rule states bits %lld..%lld for this field",
				     (long long)link->high_bit, (long long)link->low_bit);
			source = position_source_str(POSITION_SOURCE_NORMATIVE_PROSE_RANGE);
		}

		association = static_cast<const struct standard_word_association*>(sp_map_get(associations, entry->cell_id));

		if (!association)
			association = standard_word_association_unresolved();

		if (association->word_index)
			word = association->word_index;
		else
			word = association->word_label ? spv_str(association->word_label) : NULL;
		refused = spv_list();

		for (size_t i = 0; i < ranges->len; i++) {
			struct standard_stated_bit_range *item = static_cast<struct standard_stated_bit_range*>(ranges->items[i]);

			if (!standard_stated_bit_range_positional(item))
				spv_append(refused, spv_str(item->range_text));
		}

		spv_append(spans, spv_dict_of(
			"prose", link ? spv_str(sp_fmt("%lld..%lld", (long long)link->high_bit,
						       (long long)link->low_bit)) : NULL,
			"prose_source", link ? spv_str(link->requirement_source_id) : NULL,
			"index", spv_int(entry->index),
			"label", spv_str(entry->text),
			"covered", covered,
			"recommended_role", spv_str(role),
			"reason", spv_str(why),
			"position_source", spv_str(source),
			"measured", spv_bool(entry->from_geometric_span),
			"word", word,
			"word_source", spv_str(association_source_str(
				association->association_source)),
			"word_warnings", spv_from_strv(association->warnings ? association->warnings
									    : sp_strv_new()),
			"stated", stated ? spv_str(sp_fmt("%lld..%lld", (long long)stated->high_bit,
							  (long long)stated->low_bit)) : NULL,
			"geometry", spv_len(ordered)
				? spv_str(sp_fmt("%s..%s", text_of(spv_at(ordered, -1)),
						 text_of(spv_at(ordered, 0))))
				: NULL,
			"agreement", stated ? spv_str(geometry_agreement_str(
							      stated->geometry_agreement)) : NULL,
			"cell_id", spv_str(entry->cell_id),
			"refused", refused,
			"provenance", spv_str(entry->provenance),
			"source_count", spv_int(entry->source_ids ? (int64_t)entry->source_ids->len
								  : 0), NULL));
	}

	return spans;
}

/**
 * @brief Tells whether a span's text field equals a value.
 *
 * @param span   Span dict.
 * @param key    Field.
 * @param value  Text expected.
 * @return true when they are equal.
 */

static bool span_is(const sp_val *span, const char *key, const char *value)
{
	return sp_streq(spv_as_str(spv_get(span, key)), value);
}

/**
 * @brief Advises on one bitfield candidate: what the labels say, what the shapes suggest.
 *
 * Advisory only, and nothing here reads meaning out of prose. A span is
 * called a field because the label states its bits, or because it covers a
 * contiguous run of ruler labels; reserved because the visible label says so.
 *
 * @param review    The review.
 * @param table_id  Table the candidate sits on.
 * @return Dict with "candidate" (RECOMMEND_PASS, RECOMMEND_ACCEPTABLE_WARNING,
 *         RECOMMEND_FOLLOWUP or RECOMMEND_REJECT), "reasons" and "spans",
 *         and for a table that has bit-label geometry also "bit_order",
 *         "ruler_trusted" and "words"; NULL with a pending error on failure.
 * @exception StandardStructureError when no table has that identifier.
 */

sp_val *standard_structure_review_recommend(struct standard_structure_review *review,
					    const char *table_id)
{
	sp_val *table = standard_structure_review_table(review, table_id);
	sp_val *bitfield, *labels, *spans, *bit_labels, *by_row, *counts, *words_val;
	sp_val *fields, *stated, *geometric, *conflicts, *refused, *reasons;
	const char *geometric_ruler = position_source_str(POSITION_SOURCE_GEOMETRIC_RULER);
	const char *candidate;
	struct sp_set *word_set = sp_set_new();
	struct sp_strv *words;
	size_t n_labels, tiled = 0, measured = 0, unresolved_word = 0, geometric_word = 0;
	double coverage = 0, denominator;
	bool unresolved = false, trusted;
	enum bit_order order;
	const char *key;
	sp_val *value;

	if (!table)
		return NULL;

	bitfield = spv_get(review->bitfields, table_id);

	if (!bitfield)
		return spv_dict_of(
			"candidate", spv_str("RECOMMEND_REJECT"),
			"reasons",
			spv_list_of(1, spv_str("no bit-label geometry on this candidate")),
			"spans", spv_list(), NULL);

	labels = spv_list();
	bit_labels = spv_get(bitfield, "bit_labels");

	for (size_t i = 0; i < spv_len(bit_labels); i++)
		spv_append(labels, spv_get(spv_at(bit_labels, (int64_t)i), "value"));

	n_labels = spv_len(labels);
	denominator = n_labels > 1 ? (double)n_labels : 1;
	order = standard_semantic_bit_order_of(labels);
	reasons = spv_list();
	spans = span_evidence(review, table, bitfield, labels);

	if (!spans)
		return NULL;

	/*
	 * In a real bit layout the fields of a row tile the ruler between them.
	 * A word table drawn under a ruler has one centred label per row, and
	 * there the horizontal position carries no bit meaning.
	 */

	by_row = spv_dict();
	counts = spv_dict();

	for (size_t i = 0; i < spv_len(spans); i++) {
		sp_val *item = spv_at(spans, (int64_t)i), *covered, *seen;
		char *row;

		if (!span_is(item, "position_source", geometric_ruler))
			continue;

		measured++;

		/* Words are numbers or labels; the literal keeps 1 apart from "1". */

		row = spv_repr(spv_get(item, "word"));
		seen = spv_setdefault(by_row, row, spv_list());
		covered = spv_get(item, "covered");

		for (size_t j = 0; j < spv_len(covered); j++) {
			if (!spv_contains(seen, spv_at(covered, (int64_t)j)))
				spv_append(seen, spv_at(covered, (int64_t)j));
		}

		spv_set_int(counts, row, spv_get_int(counts, row, 0) + 1);
	}

	SPV_DICT_FOREACH(by_row, key, value) {
		double share = (double)spv_len(value) / denominator;

		if (spv_get_int(counts, key, 0) >= MIN_TILING_FIELDS &&
		    (double)spv_len(value) >= RULER_TILING_SHARE * denominator)
			tiled++;

		if (share > coverage)
			coverage = share;
	}

	if (measured && !tiled) {
		for (size_t i = 0; i < spv_len(spans); i++) {
			sp_val *item = spv_at(spans, (int64_t)i);

			if (!span_is(item, "position_source", geometric_ruler))
				continue;

			spv_set_str(item, "recommended_role", span_role_str(SPAN_ROLE_ROW_LABEL));
			spv_set_str(item, "position_source",
				    position_source_str(POSITION_SOURCE_UNKNOWN));
			spv_set_str(item, "reason", "no row tiles the ruler with several fields; a "
				    "centred label's position need not encode bits");
		}
	}

	fields = spv_list();
	stated = spv_list();
	geometric = spv_list();
	conflicts = spv_list();
	refused = spv_list();

	for (size_t i = 0; i < spv_len(spans); i++) {
		sp_val *item = spv_at(spans, (int64_t)i);

		if (spv_truthy(spv_get(item, "refused")))
			spv_append(refused, item);

		if (!span_is(item, "recommended_role", "FIELD") &&
		    !span_is(item, "recommended_role", "RESERVED"))
			continue;

		spv_append(fields, item);

		if (span_is(item, "position_source",
			    position_source_str(POSITION_SOURCE_STATED_RANGE))) {
			spv_append(stated, item);

			if (span_is(item, "agreement", "CONTRADICTS") ||
			    span_is(item, "agreement", "PARTIAL_OVERLAP"))
				spv_append(conflicts, item);
		}

		if (span_is(item, "position_source", geometric_ruler))
			spv_append(geometric, item);

		if (span_is(item, "provenance", "UNRESOLVED") ||
		    !spv_truthy(spv_get(item, "source_count")))
			unresolved = true;

		if (span_is(item, "word_source", "UNKNOWN"))
			unresolved_word++;

		if (span_is(item, "word_source", "GEOMETRIC_ROW"))
			geometric_word++;

		sp_set_add(word_set, text_of(spv_get(item, "word")));
	}

	trusted = standard_stated_range_ruler_is_trusted(labels,
							 STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH);
	words = sp_set_sorted(word_set);

	if (order == BIT_ORDER_UNKNOWN) {
		spv_append(reasons, spv_str("the ruler is not one ascending or descending run"));
		candidate = "RECOMMEND_REJECT";
	} else if (!spv_truthy(spv_get(bitfield, "spans"))) {
		spv_append(reasons, spv_str("no cell spans more than one ruler label"));
		candidate = "RECOMMEND_FOLLOWUP";
	} else if (!spv_len(fields)) {
		if (spv_len(by_row) || coverage)
			spv_append(reasons, spv_str(sp_fmt("no span looks like a field; best "
							   "measured row covers %.0f%% of the "
							   "ruler", coverage * 100)));
		else
			spv_append(reasons, spv_str("no span states its bits and no span looks "
						    "like a field"));

		candidate = "RECOMMEND_FOLLOWUP";
	} else if (unresolved) {
		spv_append(reasons, spv_str("a field-shaped span has no canonical source"));
		candidate = "RECOMMEND_FOLLOWUP";
	} else if (unresolved_word) {
		spv_append(reasons, spv_str(sp_fmt("%zu field(s) belong to no resolvable word",
						   unresolved_word)));
		candidate = "RECOMMEND_FOLLOWUP";
	} else if (words->len > 1 && geometric_word) {
		spv_append(reasons, spv_str(sp_fmt("%zu words, but word identity rests on "
						   "horizontal bands", words->len)));
		candidate = "RECOMMEND_FOLLOWUP";
	} else if (spv_len(refused)) {
		spv_append(reasons, spv_str(sp_fmt("%zu label(s) look like a stated range but "
						   "were refused", spv_len(refused))));
		candidate = "RECOMMEND_FOLLOWUP";
	} else if (spv_len(geometric) && n_labels < MIN_TRUSTED_RULER) {
		spv_append(reasons, spv_str(sp_fmt("only %zu ruler labels; likely a fragment of "
						   "a longer ruler, and a measured field would "
						   "inherit its bit numbers", n_labels)));
		candidate = "RECOMMEND_FOLLOWUP";
	} else if (spv_truthy(spv_get(table, "warnings"))) {
		struct sp_strv *warnings = spv_to_strv(spv_get(table, "warnings"));

		spv_append(reasons, spv_str(sp_fmt("geometry warnings: %s",
						   sp_join(", ", warnings))));
		candidate = "RECOMMEND_ACCEPTABLE_WARNING";
	} else {
		spv_append(reasons, spv_str("every field position is stated or measured against "
					    "a whole ruler, with provenance"));
		candidate = "RECOMMEND_PASS";
	}

	if (spv_len(stated))
		spv_append(reasons, spv_str(sp_fmt("%zu field position(s) stated in the label "
						   "text", spv_len(stated))));

	if (words->len > 1)
		spv_append(reasons, spv_str(sp_fmt("fields span %zu words; bits are local to each",
						   words->len)));

	/* Not a blocker: the geometry is centred text, and the text wins. */

	if (spv_len(conflicts))
		spv_append(reasons, spv_str(sp_fmt("%zu stated range(s) disagree with the "
						   "measured span; the stated range is the "
						   "authority", spv_len(conflicts))));

	spv_append(reasons, spv_str(sp_fmt("%zu ruler labels%s, %zu field-shaped spans", n_labels,
					   trusted ? " (a whole ruler)" : " (not a whole ruler)",
					   spv_len(fields))));
	words_val = spv_from_strv(words);

	return spv_dict_of("candidate", spv_str(candidate),
			   "bit_order", spv_str(bit_order_str(order)),
			   "ruler_trusted", spv_bool(trusted), "words", words_val,
			   "reasons", reasons, "spans", spans, NULL);
}

/** The spans of one word, as the bitfield panel groups them. */

struct word_group {
	sp_val *word;   /**< The word: an int, a label or None. */
	sp_val *spans;  /**< List of span dicts. */
};

/**
 * @brief Orders word groups: known words by their text, the unknown word last.
 *
 * @param a    First group.
 * @param b    Second group.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_word(const void *a, const void *b, void *ctx)
{
	const struct word_group *x = static_cast<const struct word_group*>(a), *y = static_cast<const struct word_group*>(b);
	bool xn = spv_is_none(x->word), yn = spv_is_none(y->word);

	if (xn != yn)
		return xn ? 1 : -1;

	return strcmp(text_of(x->word), text_of(y->word));
}

/**
 * @brief Finds the link that positions a span's cell.
 *
 * @param links  Map of links keyed by cell id.
 * @param span   Span dict.
 * @return The link; NULL when none targets the cell.
 */

static struct standard_normative_range_link *link_for(const struct sp_map *links,
						      const sp_val *span)
{
	for (size_t i = 0; links && i < links->len; i++) {
		struct standard_normative_range_link *link = static_cast<struct standard_normative_range_link*>(links->entries[i].value);

		if (sp_streq(link->target_cell_id, spv_as_str(spv_get(span, "cell_id"))))
			return link;
	}

	return NULL;
}

/**
 * @brief Shows the bitfield panel of one table: advice, field candidates, approval command.
 *
 * @param review    The review.
 * @param table_id  Table.
 * @param out       Stream to write to.
 * @return 0, or -1 with a pending error.
 */

static int render_bitfield(struct standard_structure_review *review, const char *table_id,
			   FILE *out)
{
	sp_val *bitfield = spv_get(review->bitfields, table_id);
	sp_val *advice, *bit_labels, *spans, *reasons;
	struct sp_strv *labels = sp_strv_new(), *roles = sp_strv_new();
	struct sp_map *groups_by_key = sp_map_new(), *links;
	struct sp_vec *groups = sp_vec_new();
	sp_val *linked = spv_list();
	char *ruler;

	if (!bitfield)
		return 0;

	advice = standard_structure_review_recommend(review, table_id);

	if (!advice)
		return -1;

	bit_labels = spv_get(bitfield, "bit_labels");

	for (size_t i = 0; i < spv_len(bit_labels); i++)
		sp_strv_push(labels, text_of(spv_get(spv_at(bit_labels, (int64_t)i), "value")));

	fprintf(out, "  bit order        : %s\n", text_of(spv_get(advice, "bit_order")));
	ruler = sp_join(" ", labels);

	if (sp_cplen(ruler) > 110)
		ruler = sp_cat(sp_cpslice(ruler, 0, 107), "...", NULL);

	fprintf(out, "  visible ruler    : %s  [%s]\n", ruler,
		spv_truthy(spv_get(advice, "ruler_trusted")) ? "whole ruler" : "RULER_FRAGMENTED");
	fprintf(out, "  words            : %s\n",
		or_none(sp_join(", ", spv_to_strv(spv_get(advice, "words")))));
	fprintf(out, "  recommendation   : %s\n", text_of(spv_get(advice, "candidate")));
	reasons = spv_get(advice, "reasons");

	for (size_t i = 0; i < spv_len(reasons); i++)
		fprintf(out, "      because      %s\n", text_of(spv_at(reasons, (int64_t)i)));

	/* Grouped by word, because a bit range means nothing without its word. */

	spans = spv_get(advice, "spans");

	for (size_t i = 0; i < spv_len(spans); i++) {
		sp_val *span = spv_at(spans, (int64_t)i);
		char *key = spv_repr(spv_get(span, "word"));
		struct word_group *group = static_cast<struct word_group*>(sp_map_get(groups_by_key, key));

		if (!group) {
			group = SP_NEW(struct word_group);
			group->word = spv_get(span, "word");
			group->spans = spv_list();
			sp_map_set(groups_by_key, key, group);
			sp_vec_push(groups, group);
		}

		spv_append(group->spans, span);
	}

	sp_vec_sort(groups, by_word, NULL);
	fprintf(out, "  field candidates (%zu):\n", spv_len(spans));

	for (size_t g = 0; g < groups->len; g++) {
		struct word_group *group = static_cast<struct word_group*>(groups->items[g]);
		sp_val *first = spv_at(group->spans, 0);
		sp_val *warnings = spv_get(first, "word_warnings");

		fprintf(out, "    word %s [%s]%s\n", sp_ljust(text_of(group->word), 6, ' '),
			text_of(spv_get(first, "word_source")),
			spv_truthy(warnings) ? sp_fmt("  %s", sp_join(", ", spv_to_strv(warnings)))
					     : "");

		for (size_t i = 0; i < spv_len(group->spans); i++) {
			sp_val *span = spv_at(group->spans, (int64_t)i);
			sp_val *covered = spv_get(span, "covered");
			struct sp_strv *values = sp_strv_new();
			const char *shown, *origin;

			for (size_t j = 0; j < spv_len(covered); j++)
				sp_strv_push(values, text_of(spv_at(covered, (int64_t)j)));

			if (values->len > 3)
				shown = sp_fmt("%s..%s", values->items[0],
					       values->items[values->len - 1]);
			else
				shown = values->len ? sp_join(",", values) : "-";

			fprintf(out, "      [%2lld] %s %s sources %s\n",
				(long long)spv_get_int(span, "index", 0),
				sp_ljust(sp_cpslice(text_of(spv_get(span, "label")), 0, 32), 32,
					 ' '),
				sp_ljust(text_of(spv_get(span, "provenance")), 22, ' '),
				text_of(spv_get(span, "source_count")));

			if (spv_truthy(spv_get(span, "measured")))
				origin = "measured span";
			else if (spv_truthy(spv_get(span, "prose")))
				origin = "prose-linked cell";
			else
				origin = "stated-range cell";

			fprintf(out, "           from     : %s\n", origin);
			fprintf(out, "           stated   : %s\n",
				spv_truthy(spv_get(span, "stated"))
					? text_of(spv_get(span, "stated")) : "-");

			if (spv_truthy(spv_get(span, "prose")))
				fprintf(out, "           PROSE    : %s  (normative rule %s)\n",
					text_of(spv_get(span, "prose")),
					text_of(spv_get(span, "prose_source")));

			fprintf(out, "           geometry : %s   (measured over %s)\n",
				spv_truthy(spv_get(span, "geometry"))
					? text_of(spv_get(span, "geometry")) : "-",
				shown);

			if (spv_truthy(spv_get(span, "agreement")))
				fprintf(out, "           status   : %s\n",
					text_of(spv_get(span, "agreement")));

			if (spv_truthy(spv_get(span, "refused")))
				fprintf(out, "           refused  : %s\n",
					sp_join(", ", spv_to_strv(spv_get(span, "refused"))));

			fprintf(out, "           authority: %s\n",
				text_of(spv_get(span, "position_source")));
			fprintf(out, "           -> %s: %s\n",
				text_of(spv_get(span, "recommended_role")),
				text_of(spv_get(span, "reason")));
		}
	}

	/*
	 * Roles classify what the diagram shows. A field a rule positions from
	 * outside the diagram is a separate decision, and is shown as one.
	 */

	for (size_t i = 0; i < spv_len(spans); i++) {
		sp_val *span = spv_at(spans, (int64_t)i);

		if (spv_truthy(spv_get(span, "prose")))
			spv_append(linked, span);
		else
			sp_strv_push(roles, text_of(spv_get(span, "recommended_role")));
	}

	fprintf(out, "  diagram field roles : %s\n", sp_join(",", roles));
	links = standard_structure_review_normative_links(review, table_id);

	if (spv_len(linked)) {
		fputs("  normative links to accept or decline:\n", out);

		for (size_t i = 0; i < spv_len(linked); i++) {
			sp_val *item = spv_at(linked, (int64_t)i);
			struct standard_normative_range_link *link = link_for(links, item);

			fprintf(out, "    %s  %s -> word %s bits %s\n",
				link ? link->link_fingerprint : "?",
				sp_repr(sp_cpslice(text_of(spv_get(item, "label")), 0, 30)),
				text_of(spv_get(item, "word")), text_of(spv_get(item, "prose")));
			fprintf(out, "        source: %s   suggested role: %s\n",
				text_of(spv_get(item, "prose_source")),
				text_of(spv_get(item, "recommended_role")));
		}
	}

	fprintf(out, "  to approve (yours to run, records your identity):\n"
		"    /standard approve-bitfield %s %s %s <PASS|ACCEPTABLE_WARNING> %s",
		review->standard_id, review->revision, text_of(spv_get(bitfield, "bitfield_id")),
		sp_join(",", roles));

	for (size_t i = 0; i < spv_len(linked); i++) {
		sp_val *item = spv_at(linked, (int64_t)i);
		struct standard_normative_range_link *link = link_for(links, item);

		if (link)
			fprintf(out, " \\\n        --accept-link %s%s", link->link_fingerprint,
				span_is(item, "recommended_role", "RESERVED") ? "=RESERVED" : "");
	}

	fputs("\n", out);

	if (spv_len(linked))
		fputs("    (use --decline-link to approve without a link; a link that is neither "
		      "accepted nor declined blocks the build)\n", out);

	return 0;
}

/**
 * @brief Shows one table with its grid and, for a bitfield candidate, its panel.
 *
 * @param review    The review.
 * @param table_id  Table.
 * @param offset    Index of the table among those walked.
 * @param total     Number of tables walked.
 * @param out       Stream to write to.
 * @return 0, or -1 with a pending error.
 */

static int render(struct standard_structure_review *review, const char *table_id,
		  int64_t offset, int64_t total, FILE *out)
{
	sp_val *table = standard_structure_review_table(review, table_id);
	char *rule = sp_repeat("=", 74), *thin = sp_repeat("-", 74), *grid;
	const char *start, *end, *pages;

	if (!table)
		return -1;

	fprintf(out, "\n%s\n", rule);
	fprintf(out, "  %lld / %lld   %s\n", (long long)offset + 1, (long long)total, table_id);
	fprintf(out, "%s\n", rule);
	start = text_of(spv_get(table, "page_start"));
	end = text_of(spv_get(table, "page_end"));
	pages = spv_eq(spv_get(table, "page_start"), spv_get(table, "page_end"))
			? start : sp_fmt("%s-%s", start, end);
	fprintf(out, "  page %s   rows %s   columns %s   %s\n", pages,
		text_of(spv_get(table, "row_count")), text_of(spv_get(table, "column_count")),
		text_of(spv_get(table, "geometry_status")));
	fprintf(out, "  caption sources   : %zu\n", spv_len(spv_get(table, "caption_source_ids")));
	fprintf(out, "  supporting sources: %zu\n",
		spv_len(spv_get(table, "supporting_source_ids")));

	if (spv_truthy(spv_get(table, "continuation_ids")))
		fprintf(out, "  continues into    : %s\n",
			sp_join(", ", spv_to_strv(spv_get(table, "continuation_ids"))));

	if (spv_truthy(spv_get(table, "_bitfield")))
		fputs("  bit-label geometry: yes (candidate only)\n", out);

	if (spv_truthy(spv_get(table, "warnings")))
		fprintf(out, "  warnings          : %s\n",
			sp_join(", ", spv_to_strv(spv_get(table, "warnings"))));

	fprintf(out, "  human verdict     : %s\n", verdict_of(review, table_id));
	fprintf(out, "%s\n", thin);
	grid = standard_structure_review_grid_text(review, table_id);

	if (!grid)
		return -1;

	fprintf(out, "%s\n", grid);
	fprintf(out, "%s\n", thin);

	return render_bitfield(review, table_id, out);
}

/**
 * @brief Writes the counts by verdict and whether approval is open.
 *
 * @param review  The review.
 * @param out     Stream to write to.
 */

static void write_summary(struct standard_structure_review *review, FILE *out)
{
	const struct sp_strv *blocking_verdicts = standard_structure_review_blocking_verdicts();
	sp_val *counts = standard_structure_review_summary(review);
	struct sp_strv *keys = sp_strv_of("TOTAL", STANDARD_STRUCTURE_REVIEW_UNREVIEWED, NULL);
	int64_t blocking = 0;

	sp_strv_extend(keys, standard_structure_review_human_verdicts());
	fputs("\nSTRUCTURE REVIEW SUMMARY\n", out);

	for (size_t i = 0; i < keys->len; i++)
		fprintf(out, "  %s %lld\n", sp_ljust(keys->items[i], 20, ' '),
			(long long)spv_get_int(counts, keys->items[i], 0));

	for (size_t i = 0; i < blocking_verdicts->len; i++)
		blocking += spv_get_int(counts, blocking_verdicts->items[i], 0);

	if (spv_get_int(counts, STANDARD_STRUCTURE_REVIEW_UNREVIEWED, 0) == 0) {
		fputs("\nSTRUCTURE REVIEW COMPLETE\n", out);
		fputs(blocking ? "  approval blocked by review findings\n"
			       : "  eligible for structure approval\n", out);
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
 * Shows each selected table with its grid and, for a bitfield candidate, the
 * advice and the approval command; reads one key per line (verdict, skip,
 * clear, back, view as SVG, quit, help) and stops at end of input.
 *
 * @param review  The review.
 * @param ids     Table ids to walk.
 * @param in      Where keys are read; NULL for the standard input.
 * @param out     Where the review is rendered; NULL for the standard output.
 * @return The number of verdicts recorded; -1 with a pending error on
 *         failure.
 * @exception StandardStructureError when the review cannot be saved.
 */

int64_t standard_structure_review_run_review(struct standard_structure_review *review,
					     const struct sp_strv *ids, FILE *in, FILE *out)
{
	int64_t offset, recorded = 0, total = (int64_t)ids->len;

	in = in ? in : stdin;
	out = out ? out : stdout;

	if (!total) {
		fputs("No table candidates match the selection.\n", out);

		return 0;
	}

	write_summary(review, out);
	fprintf(out, "\nReviewing as %s. Press ? for help.\n", review->reviewer);
	offset = standard_structure_review_resume_at(review, ids);

	while (offset >= 0 && offset < total) {
		const char *table_id = ids->items[offset], *verdict = NULL;
		char *line, *key;

		if (render(review, table_id, offset, total, out) < 0)
			return -1;

		fputs("  [p]ass [w]arning [f]ail [n]eeds-followup [s]kip [b]ack [v]iew [q]uit ? > ",
		      out);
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
			if (standard_structure_review_record(review, table_id, verdict, NULL) < 0)
				return -1;

			recorded++;
			offset++;
		} else if (sp_streq(key, "u")) {
			standard_structure_review_clear(review, table_id);
		} else if (sp_streq(key, "v")) {
			const char *path = standard_structure_review_svg(review, table_id);

			if (!path)
				return -1;

			fprintf(out, "  wrote %s\n", path);
		} else if (sp_streq(key, "s") || !*key) {
			offset++;
		} else if (sp_streq(key, "b")) {
			offset = offset > 0 ? offset - 1 : 0;
		} else if (sp_streq(key, "q")) {
			break;
		} else if (sp_streq(key, "?")) {
			fputs(help_text, out);
		} else {
			fprintf(out, "  unknown key %s; press ? for help\n", sp_repr(key));
		}
	}

	if (!standard_structure_review_save(review))
		return -1;

	write_summary(review, out);
	fprintf(out, "\nSaved to %s\n", review->path);

	return recorded;
}

/**
 * @brief Runs the structure review program on explicit streams.
 *
 * Options: `--standard` and `--revision` (required), `--root`, `--reviewer`,
 * `--only-unreviewed`, `--sample`, `--bitfields`,
 * `--only-provenance-sufficient`, `--page` and `--summary`.
 *
 * @param argv  The arguments, program name excluded.
 * @param in    Where keys are read; NULL for the standard input.
 * @param out   Where everything is written; NULL for the standard output.
 * @return 0 on success; 2 when the structures are unavailable or the
 *         arguments are wrong.
 */

int standard_structure_review_main_io(const struct sp_strv *argv, FILE *in, FILE *out)
{
	struct sp_args_parser_opt popt = {
		.prog = "standard_structure_review",
		.description = "Operator-only review of derived table geometry.",
	};
	struct sp_args *parser = sp_args_new(&popt);
	struct standard_structure_review_selection_opts selection = { 0 };
	struct standard_structure_review *review = NULL;
	struct standard_store *store;
	struct sp_strv *ids;
	const char *root;
	sp_val *options;

	sp_args_add(parser, "--standard", SP_TEMP(struct sp_args_opt, { .required = true }));
	sp_args_add(parser, "--revision", SP_TEMP(struct sp_args_opt, { .required = true }));
	sp_args_add(parser, "--root", NULL);
	sp_args_add(parser, "--reviewer", NULL);
	sp_args_add(parser, "--only-unreviewed", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE }));
	sp_args_add(parser, "--sample", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "review a stratified spread rather than every table" }));
	sp_args_add(parser, "--bitfields", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE,
		.help = "review only candidates with bit-label geometry" }));
	sp_args_add(parser, "--only-provenance-sufficient", SP_TEMP(struct sp_args_opt, {
		.action = SP_ARGS_STORE_TRUE }));
	sp_args_add(parser, "--page", SP_TEMP(struct sp_args_opt, { .type = &sp_args_type_int }));
	sp_args_add(parser, "--summary", SP_TEMP(struct sp_args_opt, { .action = SP_ARGS_STORE_TRUE }));
	options = sp_args_parse(parser, argv);

	if (!options)
		return sp_args_exit_code();

	out = out ? out : stdout;
	root = sp_args_get_str(options, "root");

	if (sp_empty(root))
		root = state_paths_standards_root();

	store = standard_store_new(root);

	if (store)
		review = standard_structure_review_new(store, sp_args_get_str(options, "standard"),
						       sp_args_get_str(options, "revision"),
						       sp_args_get_str(options, "reviewer"));

	if (!review) {
		if (sp_err_is(&StandardStructureError) || sp_err_is(&StandardStoreError) ||
		    sp_err_is(&FileNotFoundError)) {
			fprintf(out, "structure review unavailable: %s\n", sp_err_msg());
			sp_err_clear();

			return 2;
		}

		fprintf(stderr, "%s\n", sp_err_format());
		sp_err_clear();

		return 1;
	}

	if (spv_truthy(sp_args_get(options, "summary"))) {
		write_summary(review, out);

		return 0;
	}

	selection.only_unreviewed = spv_truthy(sp_args_get(options, "only_unreviewed"));
	selection.sample = spv_truthy(sp_args_get(options, "sample"));
	selection.bitfields = spv_truthy(sp_args_get(options, "bitfields"));
	selection.provenance_sufficient =
		spv_truthy(sp_args_get(options, "only_provenance_sufficient"));
	selection.page = sp_args_get(options, "page");
	ids = standard_structure_review_selection(review, &selection);

	if (!ids || standard_structure_review_run_review(review, ids, in, out) < 0) {
		fprintf(stderr, "%s\n", sp_err_format());
		sp_err_clear();

		return 1;
	}

	return 0;
}

/**
 * @brief Entry point of the `standard_structure_review` program.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit code of standard_structure_review_main_io().
 */

int standard_structure_review_main(int argc, char **argv)
{
	return standard_structure_review_main_io(sp_strv_from_argv(argc - 1, argv + 1), NULL,
						 NULL);
}

