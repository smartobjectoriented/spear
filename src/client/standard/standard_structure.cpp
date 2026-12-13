/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Deterministic table and bitfield geometry derived from a standard's layout.
 * Proposes regions, rows, columns and cells from word boxes, never meaning,
 * and keeps the canonical source ids every candidate came from.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include <client/standard/standard_structure.h>

#include <common/sp_re.h>
#include <client/standard/standard_schema.h>

SP_EXC_DEFINE(StandardStructureError, RuntimeError);

#define INTEGER "^\\d{1,3}$"
#define MIN_ROWS 2
#define MIN_FRAGMENTS_PER_ROW 2
#define MIN_BIT_LABELS 4

/*
 * A region may legitimately support a cell from a few canonical units; beyond
 * that the attribution stops being bounded and is not worth claiming.
 */

#define MAX_REGION_SOURCES 8

/*
 * Two rows of aligned labels is what a diagram looks like. Without a caption
 * vouching for it, that is not enough to accept a table without review.
 */

#define MIN_AUTO_ROWS 3
#define PUNCTUATION_ONLY "^[^\\w]*$"

/* A bullet in the first column marks a list, whatever its columns look like. */

#define BULLET \
	"^(?:[•▪◦‣⁃·*–—-]+|[0-9]{1,3}[.)])$"
#define LIST_SHARE 0.6

/* Fractions of the page, not absolute points, so page size cannot leak in. */

#define PAGE_BOTTOM_SHARE 0.80
#define PAGE_TOP_SHARE 0.25
#define CAPTION_GAP_SHARE 0.08

static const char *const geometry_status_names[] = {
	"AUTO_GEOMETRY_OK", "NEEDS_REVIEW", "REJECTED_GEOMETRY",
};

static const char *const provenance_quality_names[] = {
	"DIRECT_TEXT_MATCH", "ROW_INHERITED", "TABLE_REGION_INHERITED", "UNRESOLVED",
};

static const char *const header_candidate_names[] = { "TRUE", "FALSE", "UNKNOWN" };

/**
 * @brief Looks a name up in a table of enum names.
 *
 * @param names  The names, indexed by enum value.
 * @param n      Number of names.
 * @param text   Name to find; NULL matches nothing.
 * @return The index, or -1.
 */

static int name_index(const char *const *names, size_t n, const char *text)
{
	if (!text)
		return -1;

	for (size_t i = 0; i < n; i++) {
		if (strcmp(names[i], text) == 0)
			return (int)i;
	}

	return -1;
}

/**
 * @brief Gives the stored name of a geometry status.
 *
 * @param value  Geometry status.
 * @return Its name, e.g. "NEEDS_REVIEW".
 */

const char *geometry_status_str(enum geometry_status value)
{
	return geometry_status_names[value];
}

/**
 * @brief Reads a geometry status from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the geometry status.
 * @return false when the name is not a geometry status.
 */

bool geometry_status_parse(const char *text, enum geometry_status *out)
{
	int i = name_index(geometry_status_names, SP_ARRAY_LEN(geometry_status_names), text);

	if (i < 0)
		return false;

	*out = (enum geometry_status)i;

	return true;
}

/**
 * @brief Gives the stored name of a provenance quality.
 *
 * @param value  Provenance quality.
 * @return Its name, e.g. "ROW_INHERITED".
 */

const char *provenance_quality_str(enum provenance_quality value)
{
	return provenance_quality_names[value];
}

/**
 * @brief Reads a provenance quality from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the provenance quality.
 * @return false when the name is not a provenance quality.
 */

bool provenance_quality_parse(const char *text, enum provenance_quality *out)
{
	int i = name_index(provenance_quality_names, SP_ARRAY_LEN(provenance_quality_names), text);

	if (i < 0)
		return false;

	*out = (enum provenance_quality)i;

	return true;
}

/**
 * @brief Gives the stored name of a header verdict.
 *
 * @param value  Header verdict.
 * @return Its name, e.g. "UNKNOWN".
 */

const char *header_candidate_str(enum header_candidate value)
{
	return header_candidate_names[value];
}

/**
 * @brief Reads a header verdict from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the header verdict.
 * @return false when the name is not a header verdict.
 */

bool header_candidate_parse(const char *text, enum header_candidate *out)
{
	int i = name_index(header_candidate_names, SP_ARRAY_LEN(header_candidate_names), text);

	if (i < 0)
		return false;

	*out = (enum header_candidate)i;

	return true;
}

/**
 * @brief Serializes a box of four numbers.
 *
 * @param bbox  The box.
 * @return A list of four floats.
 */

static sp_val *box_val(const double bbox[4])
{
	return spv_list_of(4, spv_float(bbox[0]), spv_float(bbox[1]), spv_float(bbox[2]),
			   spv_float(bbox[3]));
}

/* Derived types */

/**
 * @brief Allocates a cell holding the defaults.
 *
 * @return The cell; its required fields are zero until the caller sets them.
 */

struct standard_structure_standard_table_cell *standard_structure_standard_table_cell_new(
	void)
{
	struct standard_structure_standard_table_cell *self =
		SP_NEW(struct standard_structure_standard_table_cell);

	self->source_ids = sp_strv_new();
	self->colspan_candidate = 1;
	self->rowspan_candidate = 1;
	self->warnings = sp_strv_new();
	self->provenance = PROVENANCE_QUALITY_UNRESOLVED;
	self->semantic = true;

	return self;
}

/**
 * @brief Serializes a cell, fields in declaration order.
 *
 * @param self  Cell to serialize.
 * @return A dict with one key per field.
 */

sp_val *standard_structure_standard_table_cell_to_val(
	const struct standard_structure_standard_table_cell *self)
{
	return spv_dict_of("cell_id", spv_str(self->cell_id),
			   "row_index", spv_int(self->row_index),
			   "column_index", spv_int(self->column_index),
			   "page", spv_int(self->page),
			   "bbox", box_val(self->bbox),
			   "text", spv_str(self->text),
			   "source_ids", spv_from_strv(self->source_ids),
			   "colspan_candidate", spv_int(self->colspan_candidate),
			   "rowspan_candidate", spv_int(self->rowspan_candidate),
			   "warnings", spv_from_strv(self->warnings),
			   "provenance", spv_str(provenance_quality_str(self->provenance)),
			   "semantic", spv_bool(self->semantic), NULL);
}

/**
 * @brief Allocates a row holding the defaults.
 *
 * @return The row; its required fields are zero and cells is empty.
 */

struct standard_table_row *standard_table_row_new(void)
{
	struct standard_table_row *self = SP_NEW(struct standard_table_row);

	self->cells = sp_vec_new();
	self->header_candidate = HEADER_CANDIDATE_UNKNOWN;
	self->evidence = sp_strv_new();
	self->warnings = sp_strv_new();

	return self;
}

/**
 * @brief Serializes a row and its cells.
 *
 * @param self  Row to serialize.
 * @return A dict: row_index, page, bbox, cells, header_candidate, evidence,
 *         warnings.
 */

sp_val *standard_table_row_to_val(const struct standard_table_row *self)
{
	sp_val *cells = spv_list();

	for (size_t i = 0; i < self->cells->len; i++)
		spv_append(cells,
			   standard_structure_standard_table_cell_to_val(static_cast<const struct standard_structure_standard_table_cell*>(self->cells->items[i])));

	return spv_dict_of("row_index", spv_int(self->row_index),
			   "page", spv_int(self->page),
			   "bbox", box_val(self->bbox),
			   "cells", cells,
			   "header_candidate",
			   spv_str(header_candidate_str(self->header_candidate)),
			   "evidence", spv_from_strv(self->evidence),
			   "warnings", spv_from_strv(self->warnings), NULL);
}

/**
 * @brief Allocates a zeroed bit label.
 *
 * @return The label.
 */

struct standard_bit_label *standard_bit_label_new(void)
{
	return SP_NEW(struct standard_bit_label);
}

/**
 * @brief Serializes a bit label.
 *
 * @param self  Label to serialize.
 * @return A dict: value, column_index, bbox.
 */

sp_val *standard_bit_label_to_val(const struct standard_bit_label *self)
{
	return spv_dict_of("value", spv_int(self->value),
			   "column_index", spv_int(self->column_index),
			   "bbox", box_val(self->bbox), NULL);
}

/**
 * @brief Allocates a span holding the defaults.
 *
 * @return The span; text is NULL and covered_labels an empty list.
 */

struct standard_bitfield_span *standard_bitfield_span_new(void)
{
	struct standard_bitfield_span *self = SP_NEW(struct standard_bitfield_span);

	self->covered_labels = spv_list();
	self->source_ids = sp_strv_new();
	self->warnings = sp_strv_new();

	return self;
}

/**
 * @brief Serializes a span.
 *
 * @param self  Span to serialize.
 * @return A dict: text, row_index, bbox, covered_labels, source_ids, warnings.
 */

sp_val *standard_bitfield_span_to_val(const struct standard_bitfield_span *self)
{
	return spv_dict_of("text", spv_str(self->text),
			   "row_index", spv_int(self->row_index),
			   "bbox", box_val(self->bbox),
			   "covered_labels", spv_copy(self->covered_labels),
			   "source_ids", spv_from_strv(self->source_ids),
			   "warnings", spv_from_strv(self->warnings), NULL);
}

/**
 * @brief Allocates a bitfield candidate holding the defaults.
 *
 * @return The candidate; its identities are NULL and its lists empty.
 */

struct standard_bitfield_candidate *standard_bitfield_candidate_new(void)
{
	struct standard_bitfield_candidate *self = SP_NEW(struct standard_bitfield_candidate);

	self->bit_labels = sp_vec_new();
	self->spans = sp_vec_new();
	self->evidence = sp_strv_new();
	self->warnings = sp_strv_new();
	self->review_status = "UNREVIEWED";

	return self;
}

/**
 * @brief Serializes a bitfield candidate with its labels and spans.
 *
 * @param self  Candidate to serialize.
 * @return A dict with one key per field, in declaration order.
 */

sp_val *standard_bitfield_candidate_to_val(const struct standard_bitfield_candidate *self)
{
	sp_val *labels = spv_list(), *spans = spv_list();

	for (size_t i = 0; i < self->bit_labels->len; i++)
		spv_append(labels, standard_bit_label_to_val(static_cast<const struct standard_bit_label*>(self->bit_labels->items[i])));

	for (size_t i = 0; i < self->spans->len; i++)
		spv_append(spans, standard_bitfield_span_to_val(static_cast<const struct standard_bitfield_span*>(self->spans->items[i])));

	return spv_dict_of("bitfield_id", spv_str(self->bitfield_id),
			   "table_id", spv_str(self->table_id),
			   "page", spv_int(self->page),
			   "label_row_index", spv_int(self->label_row_index),
			   "bit_labels", labels,
			   "spans", spans,
			   "evidence", spv_from_strv(self->evidence),
			   "warnings", spv_from_strv(self->warnings),
			   "review_status", spv_str(self->review_status), NULL);
}

/**
 * @brief Allocates a continuation holding the defaults.
 *
 * @return The continuation; its table identities are NULL.
 */

struct standard_table_continuation *standard_table_continuation_new(void)
{
	struct standard_table_continuation *self = SP_NEW(struct standard_table_continuation);

	self->evidence = sp_strv_new();
	self->warnings = sp_strv_new();

	return self;
}

/**
 * @brief Serializes a continuation.
 *
 * @param self  Continuation to serialize.
 * @return A dict: from_table_id, to_table_id, evidence, warnings.
 */

sp_val *standard_table_continuation_to_val(const struct standard_table_continuation *self)
{
	return spv_dict_of("from_table_id", spv_str(self->from_table_id),
			   "to_table_id", spv_str(self->to_table_id),
			   "evidence", spv_from_strv(self->evidence),
			   "warnings", spv_from_strv(self->warnings), NULL);
}

/**
 * @brief Allocates a table candidate holding the defaults.
 *
 * @return The candidate; its required fields are zero and its lists empty.
 */

struct standard_table_candidate *standard_table_candidate_new(void)
{
	struct standard_table_candidate *self = SP_NEW(struct standard_table_candidate);

	self->rows = sp_vec_new();
	self->caption_source_ids = sp_strv_new();
	self->supporting_source_ids = sp_strv_new();
	self->continuation_ids = sp_strv_new();
	self->evidence = sp_strv_new();
	self->warnings = sp_strv_new();
	self->geometry_status = GEOMETRY_STATUS_NEEDS_REVIEW;
	self->review_status = "UNREVIEWED";

	return self;
}

/**
 * @brief Serializes a table candidate with its rows and cells.
 *
 * @param self  Candidate to serialize.
 * @return A dict with one key per field, in declaration order.
 */

sp_val *standard_table_candidate_to_val(const struct standard_table_candidate *self)
{
	sp_val *rows = spv_list();

	for (size_t i = 0; i < self->rows->len; i++)
		spv_append(rows, standard_table_row_to_val(static_cast<const struct standard_table_row*>(self->rows->items[i])));

	return spv_dict_of(
		"schema_version", spv_int(self->schema_version),
		"table_id", spv_str(self->table_id),
		"standard_id", spv_str(self->standard_id),
		"revision", spv_str(self->revision),
		"corpus_fingerprint", spv_str(self->corpus_fingerprint),
		"layout_fingerprint", spv_str(self->layout_fingerprint),
		"structure_extractor_version", spv_str(self->structure_extractor_version),
		"page_start", spv_int(self->page_start),
		"page_end", spv_int(self->page_end),
		"bbox", box_val(self->bbox),
		"row_count", spv_int(self->row_count),
		"column_count", spv_int(self->column_count),
		"rows", rows,
		"caption_source_ids", spv_from_strv(self->caption_source_ids),
		"supporting_source_ids", spv_from_strv(self->supporting_source_ids),
		"continuation_ids", spv_from_strv(self->continuation_ids),
		"evidence", spv_from_strv(self->evidence),
		"warnings", spv_from_strv(self->warnings),
		"geometry_status", spv_str(geometry_status_str(self->geometry_status)),
		"review_status", spv_str(self->review_status), NULL);
}

/**
 * @brief Lays the table out as text, for an operator to read at a glance.
 *
 * @param self  Table to lay out.
 * @return One struct sp_strv * per row, column_count texts each; a column no
 *         cell of the row occupies holds "".
 */

struct sp_vec *standard_table_candidate_grid(const struct standard_table_candidate *self)
{
	struct sp_vec *table = sp_vec_new();

	for (size_t i = 0; i < self->rows->len; i++) {
		const struct standard_table_row *row = static_cast<const struct standard_table_row*>(self->rows->items[i]);
		struct sp_strv *line = sp_strv_new();

		for (int64_t c = 0; c < self->column_count; c++)
			sp_strv_push(line, "");

		for (size_t j = 0; j < row->cells->len; j++) {
			const struct standard_structure_standard_table_cell *cell =
				static_cast<const struct standard_structure_standard_table_cell*>(row->cells->items[j]);

			if (0 <= cell->column_index && cell->column_index < self->column_count)
				line->items[cell->column_index] = cell->text;
		}

		sp_vec_push(table, line);
	}

	return table;
}

/* Page geometry */

/** One layout line, as a positioned run of text. */

struct fragment {
	double x0, y0, x1, y1;
	const char *text;
	int64_t column_index;	/**< -1 until columns are assigned */
};

/** Fragments that sit on the same visual line. */

struct band {
	double y0, y1;
	struct sp_vec *fragments;	/**< struct fragment * */
};

/** What the canonical corpus says about one unit of a page. */

struct entry {
	const char *source_id;
	const char *text;	/**< normalized unit text */
	const char *kind;	/**< content type name */
};

/**
 * @brief Rounds a number to some decimals, the exact decimal value deciding.
 *
 * @param x       Number to round.
 * @param digits  Decimals to keep.
 * @return The nearest number with that many decimals.
 */

static double round_to(double x, int digits)
{
	char text[512];

	snprintf(text, sizeof(text), "%.*f", digits, x);

	return strtod(text, NULL);
}

/**
 * @brief Sorts numbers in place, ascending.
 *
 * @param values  Numbers.
 * @param n       How many.
 */

static void sort_doubles(double *values, size_t n)
{
	for (size_t i = 1; i < n; i++) {
		double v = values[i];
		size_t j = i;

		while (j > 0 && values[j - 1] > v) {
			values[j] = values[j - 1];
			j--;
		}
		values[j] = v;
	}
}

/**
 * @brief Gives the median of some numbers, the mean of the middle two for an even count.
 *
 * @param values  Numbers; not modified.
 * @param n       How many, at least one.
 * @return The median.
 */

static double median(const double *values, size_t n)
{
	double *copy = SP_NEW_N(double, n);

	memcpy(copy, values, n * sizeof(double));
	sort_doubles(copy, n);
	if (n % 2 == 1)
		return copy[n / 2];

	return (copy[n / 2 - 1] + copy[n / 2]) / 2;
}

/**
 * @brief Gives the population standard deviation of some numbers.
 *
 * @param values  Numbers.
 * @param n       How many, at least one.
 * @return The deviation.
 */

static double pstdev(const double *values, size_t n)
{
	double mean = 0, ss = 0;

	for (size_t i = 0; i < n; i++)
		mean += values[i];
	mean /= (double)n;
	for (size_t i = 0; i < n; i++)
		ss += (values[i] - mean) * (values[i] - mean);

	return sqrt(ss / (double)n);
}

/**
 * @brief Collapses white-space runs to one space and trims the ends.
 *
 * @param text  Text.
 * @return The normalized text.
 */

static char *normalize(const char *text)
{
	return sp_join(" ", sp_split(text ? text : "", NULL));
}

/**
 * @brief Vertical centre of a band.
 *
 * @param band  Band.
 * @return Halfway between its top and bottom.
 */

static double band_centre(const struct band *band)
{
	return (band->y0 + band->y1) / 2;
}

/**
 * @brief Orders fragments by left edge.
 *
 * @param a    First fragment.
 * @param b    Second fragment.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_x0(const void *a, const void *b, void *ctx)
{
	const struct fragment *x = static_cast<const struct fragment*>(a), *y = static_cast<const struct fragment*>(b);

	return (x->x0 > y->x0) - (x->x0 < y->x0);
}

/**
 * @brief Orders fragments top to bottom, then left to right.
 *
 * @param a    First fragment.
 * @param b    Second fragment.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_y0_x0(const void *a, const void *b, void *ctx)
{
	const struct fragment *x = static_cast<const struct fragment*>(a), *y = static_cast<const struct fragment*>(b);

	if (x->y0 != y->y0)
		return x->y0 < y->y0 ? -1 : 1;

	return (x->x0 > y->x0) - (x->x0 < y->x0);
}

/**
 * @brief Text of a band: its fragments left to right, joined by spaces.
 *
 * @param band  Band.
 * @return The text.
 */

static char *band_text(const struct band *band)
{
	struct sp_vec *sorted = sp_vec_copy(band->fragments);
	struct sp_strv *parts = sp_strv_new();

	sp_vec_sort(sorted, by_x0, NULL);
	for (size_t i = 0; i < sorted->len; i++)
		sp_strv_push(parts, ((struct fragment *)sorted->items[i])->text);

	return sp_join(" ", parts);
}

/**
 * @brief Gives the value under a key of a dict, failing when it is absent.
 *
 * @param d    Dict.
 * @param key  Key.
 * @return The value, possibly NULL for None; NULL with a pending error when
 *         the key is absent.
 * @exception KeyError when the key is absent.
 */

static sp_val *require(const sp_val *d, const char *key)
{
	if (!spv_has(d, key))
		return static_cast<sp_val*>(sp_raise(&KeyError, "'%s'", key));

	return spv_get(d, key);
}

/**
 * @brief Turns every non-empty layout line of a page into a fragment.
 *
 * @param page  Layout page.
 * @return The fragments (struct fragment *); NULL with a pending error.
 * @exception KeyError when a block, line or word lacks a key.
 */

static struct sp_vec *page_fragments(const sp_val *page)
{
	struct sp_vec *fragments = sp_vec_new();
	sp_val *blocks, *block, *lines, *line, *words, *word, *box;

	blocks = require(page, "blocks");
	if (!blocks && sp_err())
		return NULL;

	SPV_LIST_FOREACH(blocks, block) {
		lines = require(block, "lines");
		if (!lines && sp_err())
			return NULL;

		SPV_LIST_FOREACH(lines, line) {
			struct sp_strv *parts = sp_strv_new();
			struct fragment *fragment;
			char *text;

			words = require(line, "words");
			if (!words && sp_err())
				return NULL;

			if (!spv_truthy(words))
				continue;

			SPV_LIST_FOREACH(words, word) {
				sp_val *t = require(word, "text");

				if (!t && sp_err())
					return NULL;

				sp_strv_push(parts, spv_str_or(t, ""));
			}

			text = normalize(sp_join(" ", parts));
			if (sp_empty(text))
				continue;

			box = require(line, "bbox");
			if (!box && sp_err())
				return NULL;

			fragment = SP_NEW(struct fragment);
			fragment->x0 = spv_as_float(spv_at(box, 0), 0.0);
			fragment->y0 = spv_as_float(spv_at(box, 1), 0.0);
			fragment->x1 = spv_as_float(spv_at(box, 2), 0.0);
			fragment->y1 = spv_as_float(spv_at(box, 3), 0.0);
			fragment->text = text;
			fragment->column_index = -1;
			sp_vec_push(fragments, fragment);
		}
	}

	return fragments;
}

/**
 * @brief Orders bands by top edge.
 *
 * @param a    First band.
 * @param b    Second band.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int band_by_y0(const void *a, const void *b, void *ctx)
{
	const struct band *x = static_cast<const struct band*>(a), *y = static_cast<const struct band*>(b);

	return (x->y0 > y->y0) - (x->y0 < y->y0);
}

/**
 * @brief Groups fragments that sit on the same visual line into one band.
 *
 * Poppler emits a separate line per table cell, so a row of a table arrives
 * as several fragments sharing a y range rather than as one line.
 *
 * @param fragments  Fragments of one page.
 * @return The bands, top to bottom (struct band *).
 */

static struct sp_vec *bands_of(const struct sp_vec *fragments)
{
	struct sp_vec *bands = sp_vec_new();
	struct sp_vec *sorted;
	double *heights;
	size_t nh = 0;
	double tolerance;

	if (fragments->len == 0)
		return bands;

	heights = SP_NEW_N(double, fragments->len);
	for (size_t i = 0; i < fragments->len; i++) {
		const struct fragment *f = static_cast<const struct fragment*>(fragments->items[i]);

		if (f->y1 > f->y0)
			heights[nh++] = f->y1 - f->y0;
	}

	tolerance = nh ? median(heights, nh) * 0.6 : 1.0;
	sorted = sp_vec_copy(fragments);
	sp_vec_sort(sorted, by_y0_x0, NULL);

	for (size_t i = 0; i < sorted->len; i++) {
		struct fragment *fragment = static_cast<struct fragment*>(sorted->items[i]);
		bool placed = false;

		for (size_t j = bands->len; j-- > 0;) {
			struct band *band = static_cast<struct band*>(bands->items[j]);
			double centre = (fragment->y0 + fragment->y1) / 2;

			if (fabs(band_centre(band) - centre) <= tolerance) {
				sp_vec_push(band->fragments, fragment);
				band->y0 = fmin(band->y0, fragment->y0);
				band->y1 = fmax(band->y1, fragment->y1);
				placed = true;
				break;
			}
		}

		if (!placed) {
			struct band *band = SP_NEW(struct band);

			band->y0 = fragment->y0;
			band->y1 = fragment->y1;
			band->fragments = sp_vec_new();
			sp_vec_push(band->fragments, fragment);
			sp_vec_push(bands, band);
		}
	}

	sp_vec_sort(bands, band_by_y0, NULL);

	return bands;
}

/**
 * @brief Gives the typical width of one character on a page.
 *
 * @param fragments  Fragments to measure (struct fragment *).
 * @return The median width per character; 4.0 when nothing has a width.
 */

static double character_width(const struct sp_vec *fragments)
{
	double *widths = SP_NEW_N(double, fragments->len ? fragments->len : 1);
	size_t n = 0;

	for (size_t i = 0; i < fragments->len; i++) {
		const struct fragment *f = static_cast<const struct fragment*>(fragments->items[i]);
		size_t len = sp_cplen(f->text);

		if (f->x1 > f->x0)
			widths[n++] = (f->x1 - f->x0) / (double)(len > 1 ? len : 1);
	}

	return n ? median(widths, n) : 4.0;
}

/**
 * @brief Finds the runs of adjacent bands that look like table rows rather than prose.
 *
 * A wide vertical gap ends a run, so two tables on one page stay apart. A run
 * has to open and close on a multi-fragment band, which is what keeps aligned
 * prose and numbered lists out: those are one fragment per line.
 *
 * @param bands     Bands of one page, top to bottom.
 * @param excluded  Texts the canonical pass read as something other than a row.
 * @return The regions, each a struct sp_vec * of struct band *.
 */

static struct sp_vec *regions_of(const struct sp_vec *bands, const struct sp_set *excluded)
{
	struct sp_vec *runs = sp_vec_new(), *run = sp_vec_new(), *regions = sp_vec_new();
	double *gaps;
	size_t ng = 0;
	double gap_limit;

	if (bands->len == 0)
		return regions;

	gaps = SP_NEW_N(double, bands->len);
	for (size_t i = 0; i + 1 < bands->len; i++) {
		const struct band *earlier = static_cast<const struct band*>(bands->items[i]), *later = static_cast<const struct band*>(bands->items[i + 1]);

		if (later->y0 >= earlier->y1)
			gaps[ng++] = later->y0 - earlier->y1;
	}

	gap_limit = ng ? fmax(median(gaps, ng) * 3, 12.0) : 24.0;

	for (size_t i = 0; i < bands->len; i++) {
		struct band *band = static_cast<struct band*>(bands->items[i]);

		if (sp_set_has(excluded, band_text(band))) {
			/* A heading or a caption ends the run rather than joining it. */

			if (run->len) {
				sp_vec_push(runs, run);
				run = sp_vec_new();
			}

			continue;
		}

		if (run->len &&
		    (band->y0 - ((struct band *)run->items[run->len - 1])->y1) > gap_limit) {
			sp_vec_push(runs, run);
			run = sp_vec_new();
		}

		sp_vec_push(run, band);
	}

	if (run->len)
		sp_vec_push(runs, run);

	for (size_t i = 0; i < runs->len; i++) {
		struct sp_vec *trimmed = sp_vec_copy(static_cast<const struct sp_vec*>(runs->items[i]));
		size_t wide = 0;

		while (trimmed->len &&
		       ((struct band *)trimmed->items[0])->fragments->len < MIN_FRAGMENTS_PER_ROW)
			sp_vec_pop(trimmed, 0);

		while (trimmed->len &&
		       ((struct band *)trimmed->items[trimmed->len - 1])->fragments->len <
			       MIN_FRAGMENTS_PER_ROW)
			sp_vec_pop(trimmed, -1);

		for (size_t j = 0; j < trimmed->len; j++) {
			const struct band *band = static_cast<const struct band*>(trimmed->items[j]);

			if (band->fragments->len >= MIN_FRAGMENTS_PER_ROW)
				wide++;
		}

		if (wide >= MIN_ROWS)
			sp_vec_push(regions, trimmed);
	}

	return regions;
}

/**
 * @brief Clusters the fragments' left edges into column positions.
 *
 * @param region     Bands of the region (struct band *).
 * @param tolerance  Largest gap between edges of one column.
 * @param n          Receives the number of columns.
 * @return The median edge of each cluster, left to right.
 */

static double *columns_of(const struct sp_vec *region, double tolerance, size_t *n)
{
	size_t count = 0, k = 0, nc = 0, start = 0;
	double *edges, *centres;

	for (size_t i = 0; i < region->len; i++)
		count += ((struct band *)region->items[i])->fragments->len;

	*n = 0;
	if (count == 0)
		return NULL;

	edges = SP_NEW_N(double, count);
	for (size_t i = 0; i < region->len; i++) {
		const struct band *band = static_cast<const struct band*>(region->items[i]);

		for (size_t j = 0; j < band->fragments->len; j++)
			edges[k++] = ((struct fragment *)band->fragments->items[j])->x0;
	}

	sort_doubles(edges, count);
	centres = SP_NEW_N(double, count);
	for (size_t i = 1; i <= count; i++) {
		if (i == count || edges[i] - edges[i - 1] > tolerance) {
			centres[nc++] = median(edges + start, i - start);
			start = i;
		}
	}

	*n = nc;

	return centres;
}

/**
 * @brief Assigns every fragment of a region to its nearest column.
 *
 * @param region     Bands of the region (struct band *).
 * @param centres    Column positions.
 * @param nc         Number of columns.
 * @param tolerance  Column tolerance; unused by the assignment itself.
 */

static void assign_columns(const struct sp_vec *region, const double *centres, size_t nc,
			   double tolerance)
{
	for (size_t i = 0; i < region->len; i++) {
		const struct band *band = static_cast<const struct band*>(region->items[i]);

		for (size_t j = 0; j < band->fragments->len; j++) {
			struct fragment *fragment = static_cast<struct fragment*>(band->fragments->items[j]);
			size_t best = 0;

			for (size_t c = 1; c < nc; c++) {
				double here = fabs(fragment->x0 - centres[c]);

				if (here < fabs(fragment->x0 - centres[best]))
					best = c;
			}

			fragment->column_index = (int64_t)best;
		}
	}
}

/**
 * @brief Tells how many columns a cell reaches across, and whether it lines up with them.
 *
 * A field label covering four bit columns is ordinary table geometry. It is
 * only ambiguous when its edge falls inside a column instead of beside one.
 *
 * @param members    Fragments of the cell (struct fragment *).
 * @param centres    Column positions.
 * @param nc         Number of columns.
 * @param tolerance  Column tolerance.
 * @param aligned    Receives whether the left edge lines up with the first
 *                   column covered.
 * @return The number of columns covered, at least 1.
 */

static int64_t span_of(const struct sp_vec *members, const double *centres, size_t nc,
		       double tolerance, bool *aligned)
{
	double x0 = INFINITY, x1 = -INFINITY;
	int64_t covered = 0;
	ssize_t first = -1;

	for (size_t i = 0; i < members->len; i++) {
		const struct fragment *f = static_cast<const struct fragment*>(members->items[i]);

		x0 = fmin(x0, f->x0);
		x1 = fmax(x1, f->x1);
	}

	for (size_t c = 0; c < nc; c++) {
		if (x0 - tolerance <= centres[c] && centres[c] <= x1 + tolerance) {
			if (first < 0)
				first = (ssize_t)c;
			covered++;
		}
	}

	if (covered <= 1) {
		*aligned = true;
		return 1;
	}

	*aligned = fabs(x0 - centres[first]) <= tolerance;

	return covered;
}

/** A row of a region: the band that opens it and the bands that wrap into it. */

struct grouped_row {
	struct band *band;
	struct sp_vec *wrapped;	/**< struct band * */
};

/**
 * @brief Attaches a band that only continues earlier cells to the row above it.
 *
 * A wrapped cell sits closer to the line above than a new row would, and
 * never starts the first column.
 *
 * @param region  Bands of the region (struct band *).
 * @return The rows (struct grouped_row *).
 */

static struct sp_vec *merge_wrapped(const struct sp_vec *region)
{
	struct sp_vec *rows = sp_vec_new();
	double *pitches = SP_NEW_N(double, region->len ? region->len : 1);
	size_t np = 0;
	double typical;

	for (size_t i = 0; i + 1 < region->len; i++) {
		const struct band *earlier = static_cast<const struct band*>(region->items[i]), *later = static_cast<const struct band*>(region->items[i + 1]);

		if (later->y0 >= earlier->y1)
			pitches[np++] = later->y0 - earlier->y1;
	}

	typical = np ? median(pitches, np) : 0.0;

	for (size_t i = 0; i < region->len; i++) {
		struct band *band = static_cast<struct band*>(region->items[i]);
		bool opens_first_column = false;
		struct grouped_row *row;

		for (size_t j = 0; j < band->fragments->len; j++) {
			if (((struct fragment *)band->fragments->items[j])->column_index == 0)
				opens_first_column = true;
		}

		if (rows->len && !opens_first_column) {
			struct grouped_row *last = static_cast<struct grouped_row*>(rows->items[rows->len - 1]);
			double gap = band->y0 - last->band->y1;

			if (gap <= typical) {
				sp_vec_push(last->wrapped, band);
				continue;
			}
		}

		row = SP_NEW(struct grouped_row);
		row->band = band;
		row->wrapped = sp_vec_new();
		sp_vec_push(rows, row);
	}

	return rows;
}

/**
 * @brief Tells whether a text is a small unsigned integer, as a bit label is.
 *
 * @param value  Text; NULL or "" is not.
 * @return true for one to three digits.
 */

static bool is_integer(const char *value)
{
	return !sp_empty(value) && sp_re_match_p(INTEGER, 0, value);
}

/**
 * @brief Reads a text known to be a small integer.
 *
 * @param value  Text matching INTEGER.
 * @return Its value.
 */

static int64_t int_of(const char *value)
{
	int64_t out = 0;

	sp_parse_int(value, &out);

	return out;
}

/**
 * @brief Judges whether the first row of a grid reads as its header.
 *
 * @param cells  Texts of the first row.
 * @param grid   The whole grid (struct sp_strv * per row); rows after the
 *               first are the ones below.
 * @return TRUE when every populated cell is a label and the rows below exist;
 *         UNKNOWN otherwise.
 */

static enum header_candidate looks_like_header(const struct sp_strv *cells,
					       const struct sp_vec *grid)
{
	size_t text = 0, labelled = 0, numeric_below = 0;

	for (size_t i = 0; i < cells->len; i++) {
		if (sp_empty(cells->items[i]))
			continue;

		text++;
		if (!is_integer(cells->items[i]))
			labelled++;
	}

	if (text < 2)
		return HEADER_CANDIDATE_UNKNOWN;

	if (labelled != text)
		return HEADER_CANDIDATE_UNKNOWN;

	for (size_t r = 1; r < grid->len; r++) {
		const struct sp_strv *row = static_cast<const struct sp_strv*>(grid->items[r]);

		for (size_t i = 0; i < row->len; i++) {
			if (is_integer(row->items[i]))
				numeric_below++;
		}
	}

	if (numeric_below)
		return HEADER_CANDIDATE_TRUE;

	return grid->len <= 1 ? HEADER_CANDIDATE_UNKNOWN : HEADER_CANDIDATE_TRUE;
}

/**
 * @brief Tells whether the first column is a bullet, which makes this a list.
 *
 * Only rows that populate the first column count: the wrapped continuation of
 * a list item leaves it empty and should not dilute the evidence.
 *
 * @param grid  Grid (struct sp_strv * per row).
 * @return true when bullets make up enough of the first column.
 */

static bool bullet_led(const struct sp_vec *grid)
{
	size_t first = 0, bullets = 0;

	for (size_t r = 0; r < grid->len; r++) {
		const struct sp_strv *line = static_cast<const struct sp_strv*>(grid->items[r]);

		if (line->len == 0 || sp_empty(line->items[0]))
			continue;

		first++;
		if (sp_re_match_p(BULLET, 0, line->items[0]))
			bullets++;
	}

	if (first < 2)
		return false;

	return (double)bullets >= LIST_SHARE * (double)first;
}

/**
 * @brief Finds the longest run of consecutive integers in a row, by column index.
 *
 * A bit ruler is usually introduced by a label, so the run is looked for
 * inside the row rather than required to be the row.
 *
 * @param values  Texts of the row, "" for an empty column.
 * @param start   Receives the first column of the run.
 * @param end     Receives the column just past the run.
 * @return false when no run of enough consecutive labels exists.
 */

static bool bit_label_run(const struct sp_strv *values, int64_t *start, int64_t *end)
{
	bool have_best = false;
	int64_t best0 = 0, best1 = 0, run_start = -1;
	int64_t n = (int64_t)values->len;
	struct sp_vec *numbers;
	int64_t step = 0;

	for (int64_t index = 0; index < n; index++) {
		const char *value = values->items[index];

		if (is_integer(value)) {
			const char *before;

			if (run_start < 0) {
				run_start = index;
				continue;
			}

			before = values->items[index - 1];
			if (!is_integer(before) || llabs(int_of(value) - int_of(before)) != 1) {
				if (!have_best || (index - run_start) > (best1 - best0)) {
					best0 = run_start;
					best1 = index;
					have_best = true;
				}

				run_start = index;
			}
		} else {
			if (run_start >= 0 &&
			    (!have_best || (index - run_start) > (best1 - best0))) {
				best0 = run_start;
				best1 = index;
				have_best = true;
			}

			run_start = -1;
		}
	}

	if (run_start >= 0 && (!have_best || (n - run_start) > (best1 - best0))) {
		best0 = run_start;
		best1 = n;
		have_best = true;
	}

	if (!have_best)
		return false;

	numbers = sp_vec_new();
	for (int64_t index = best0; index < best1; index++) {
		if (!sp_empty(values->items[index]))
			sp_vec_push(numbers, (void *)values->items[index]);
	}

	if (numbers->len < MIN_BIT_LABELS)
		return false;

	for (size_t i = 0; i + 1 < numbers->len; i++) {
		int64_t d = int_of(static_cast<const char*>(numbers->items[i + 1])) - int_of(static_cast<const char*>(numbers->items[i]));

		if (d != 1 && d != -1)
			return false;

		if (i > 0 && d != step)
			return false;

		step = d;
	}

	*start = best0;
	*end = best1;

	return true;
}

/**
 * @brief Builds a short deterministic identifier from some parts.
 *
 * @param prefix  Kind of the thing identified.
 * @param parts   The identifying parts, a list.
 * @return "<prefix>-" and 16 hex digits of the parts' fingerprint.
 */

static char *identifier(const char *prefix, sp_val *parts)
{
	char *hash = standard_schema_sha256_json(parts);

	return sp_fmt("%s-%s", prefix, hash ? sp_slice(hash, 0, 16) : "");
}

/**
 * @brief Allocates an empty structure set.
 *
 * @return The set, with three empty lists.
 */

struct standard_structure_set *standard_structure_set_new(void)
{
	struct standard_structure_set *self = SP_NEW(struct standard_structure_set);

	self->tables = sp_vec_new();
	self->bitfields = sp_vec_new();
	self->continuations = sp_vec_new();

	return self;
}

/**
 * @brief Serializes a structure set.
 *
 * @param self  Set to serialize.
 * @return A dict: tables, bitfields, continuations.
 */

sp_val *standard_structure_set_to_val(const struct standard_structure_set *self)
{
	sp_val *tables = spv_list(), *bitfields = spv_list(), *continuations = spv_list();

	for (size_t i = 0; i < self->tables->len; i++)
		spv_append(tables, standard_table_candidate_to_val(static_cast<const struct standard_table_candidate*>(self->tables->items[i])));

	for (size_t i = 0; i < self->bitfields->len; i++)
		spv_append(bitfields,
			   standard_bitfield_candidate_to_val(static_cast<const struct standard_bitfield_candidate*>(self->bitfields->items[i])));

	for (size_t i = 0; i < self->continuations->len; i++)
		spv_append(continuations,
			   standard_table_continuation_to_val(static_cast<const struct standard_table_continuation*>(self->continuations->items[i])));

	return spv_dict_of("tables", tables, "bitfields", bitfields,
			   "continuations", continuations, NULL);
}

/**
 * @brief Indexes the canonical units by page, for provenance lookups.
 *
 * @param units  Units (struct standard_document_unit *).
 * @return Map of page number text to a struct sp_vec * of struct entry *.
 */

static struct sp_map *page_sources(const struct sp_vec *units)
{
	struct sp_map *index = sp_map_new();

	for (size_t i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);
		struct entry *entry = SP_NEW(struct entry);

		entry->source_id = unit->source_id;
		entry->text = normalize(unit->text);
		entry->kind = standard_content_type_str(unit->content_type);
		sp_vec_push(static_cast<struct sp_vec*>(sp_map_setdefault(index, sp_int_str(unit->page), sp_vec_new())), entry);
	}

	return index;
}

/**
 * @brief Collects the text the canonical pass already read as a heading, caption
 *        or furniture.
 *
 * A clause heading is often set as a number and a title far apart, which
 * looks exactly like a two-column row. The canonical extractor has already
 * decided what those lines are, so the geometry pass defers to it.
 *
 * @param units  Units (struct standard_document_unit *).
 * @param page   Page to collect for.
 * @return The normalized texts.
 */

static struct sp_set *not_table_rows(const struct sp_vec *units, int64_t page)
{
	struct sp_set *excluded = sp_set_new();

	for (size_t i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);

		if (unit->page != page)
			continue;

		if (unit->layout_kind == STANDARD_LAYOUT_KIND_HEADING ||
		    unit->layout_kind == STANDARD_LAYOUT_KIND_FURNITURE ||
		    unit->layout_kind == STANDARD_LAYOUT_KIND_TOC_ENTRY ||
		    unit->content_type == STANDARD_CONTENT_TYPE_TABLE ||
		    unit->content_type == STANDARD_CONTENT_TYPE_FIGURE)
			sp_set_add(excluded, normalize(unit->text));
	}

	return excluded;
}

/**
 * @brief Finds the canonical units whose text some geometry came from.
 *
 * @param text     Text of the geometry.
 * @param entries  Units of the page (struct entry *).
 * @return Their source ids, each once, in page order.
 */

static struct sp_strv *sources_for(const char *text, const struct sp_vec *entries)
{
	char *probe = normalize(text);
	size_t probe_len = sp_cplen(probe);
	struct sp_strv *found = sp_strv_new();

	if (sp_empty(probe))
		return found;

	for (size_t i = 0; entries && i < entries->len; i++) {
		const struct entry *entry = static_cast<const struct entry*>(entries->items[i]);

		if (sp_streq(probe, entry->text) ||
		    (probe_len >= 4 && sp_contains(entry->text, probe)) ||
		    (sp_cplen(entry->text) >= 4 && sp_contains(probe, entry->text)))
			sp_strv_push(found, entry->source_id);
	}

	return sp_strv_unique(found);
}

/**
 * @brief Finds a genuine caption of one kind sitting just above a region.
 *
 * @param region       Bands of the region (struct band *).
 * @param bands        Every band of the page.
 * @param entries      Units of the page (struct entry *).
 * @param page_height  Height of the page.
 * @param kind         Content type name the caption must have.
 * @return The caption's source id alone, or an empty list.
 */

static struct sp_strv *caption_for(const struct sp_vec *region, const struct sp_vec *bands,
				   const struct sp_vec *entries, double page_height,
				   const char *kind)
{
	struct sp_map *captions = sp_map_new();
	struct sp_strv *out = sp_strv_new();
	double top, limit, best_y = 0;
	const char *best = NULL;

	for (size_t i = 0; entries && i < entries->len; i++) {
		const struct entry *entry = static_cast<const struct entry*>(entries->items[i]);

		if (sp_streq(entry->kind, kind))
			sp_map_set(captions, entry->text, (void *)entry->source_id);
	}

	if (sp_map_len(captions) == 0)
		return out;

	top = ((struct band *)region->items[0])->y0;
	limit = page_height * CAPTION_GAP_SHARE;

	for (size_t i = 0; i < bands->len; i++) {
		const struct band *band = static_cast<const struct band*>(bands->items[i]);
		const char *source_id;

		if (band->y1 > top || (top - band->y1) > limit)
			continue;

		source_id = static_cast<const char*>(sp_map_get(captions, band_text(band)));
		if (source_id && (!best || band->y1 > best_y)) {
			best_y = band->y1;
			best = source_id;
		}
	}

	if (best)
		sp_strv_push(out, best);

	return out;
}

/**
 * @brief Orders the integer keys of a map numerically.
 *
 * @param a    First key.
 * @param b    Second key.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int key_by_number(const void *a, const void *b, void *ctx)
{
	int64_t x = sp_to_int(static_cast<const char*>(a)), y = sp_to_int(static_cast<const char*>(b));

	return (x > y) - (x < y);
}

/**
 * @brief Copies a cell, so that a changed version does not alter the original.
 *
 * @param cell  Cell to copy.
 * @return The copy.
 */

static struct standard_structure_standard_table_cell *copy_cell(
	const struct standard_structure_standard_table_cell *cell)
{
	struct standard_structure_standard_table_cell *copy =
		SP_NEW(struct standard_structure_standard_table_cell);

	*copy = *cell;

	return copy;
}

/**
 * @brief Gives a list of the four numbers of a box, rounded to two decimals.
 *
 * @param box  The box.
 * @return A list of four floats.
 */

static sp_val *rounded2(const double box[4])
{
	return spv_list_of(4, spv_float(round_to(box[0], 2)), spv_float(round_to(box[1], 2)),
			   spv_float(round_to(box[2], 2)), spv_float(round_to(box[3], 2)));
}

/** What a table is built from, beyond its region. */

struct build_context {
	int64_t page;
	const sp_val *page_size;	/**< list of four numbers */
	const struct sp_vec *bands;	/**< every band of the page */
	const struct sp_vec *entries;	/**< units of the page */
	const char *standard_id;
	const char *revision;
	const char *corpus_fingerprint;
	const char *layout_fingerprint;
};

/**
 * @brief Builds one table candidate from a region of bands.
 *
 * @param region  Bands of the region (struct band *).
 * @param ctx     Page and identities.
 * @return The candidate, or NULL when the region has too few columns or rows.
 */

static struct standard_table_candidate *build_table(const struct sp_vec *region,
						    const struct build_context *ctx)
{
	struct sp_vec *fragments = sp_vec_new(), *grouped, *rows = sp_vec_new(), *grid;
	struct sp_strv *warnings = sp_strv_new(), *evidence = sp_strv_new();
	struct sp_strv *supporting = sp_strv_new(), *figure_caption, *table_caption;
	struct sp_strv *region_sources;
	struct standard_table_candidate *table;
	struct standard_table_row *first_row;
	enum header_candidate header;
	double tolerance, *centres, box[4];
	size_t nc;
	bool vouched, any;
	sp_val *grid_val;
	double page_height = spv_as_float(spv_at(ctx->page_size, 3), 0.0);

	for (size_t i = 0; i < region->len; i++)
		sp_vec_extend(fragments, ((struct band *)region->items[i])->fragments);

	tolerance = fmax(character_width(fragments) * 2.0, 3.0);
	centres = columns_of(region, tolerance, &nc);
	if (nc < 2)
		return NULL;

	assign_columns(region, centres, nc, tolerance);
	grouped = merge_wrapped(region);

	sp_strv_push(evidence, sp_fmt("columns inferred from %zu fragments", fragments->len));
	sp_strv_push(evidence, sp_fmt("column tolerance %.1fpt", tolerance));

	for (size_t row_index = 0; row_index < grouped->len; row_index++) {
		struct grouped_row *group = static_cast<struct grouped_row*>(grouped->items[row_index]);
		struct sp_map *cells = sp_map_new();	/* column index -> struct sp_vec * */
		struct sp_vec *all = sp_vec_new(), *row_cells = sp_vec_new();
		struct sp_strv *row_sources, *row_warnings = sp_strv_new(), *parts, *inherited;
		struct sp_strv *keys;
		struct sp_set *columns_seen = sp_set_new();
		struct standard_table_row *row;
		struct sp_vec *groups;
		char *row_text;

		for (size_t j = 0; j < group->band->fragments->len; j++) {
			struct fragment *f = static_cast<struct fragment*>(group->band->fragments->items[j]);

			sp_vec_push(static_cast<struct sp_vec*>(sp_map_setdefault(cells, sp_int_str(f->column_index),
						      sp_vec_new())), f);
		}

		for (size_t w = 0; w < group->wrapped->len; w++) {
			struct band *extra = static_cast<struct band*>(group->wrapped->items[w]);

			for (size_t j = 0; j < extra->fragments->len; j++) {
				struct fragment *f = static_cast<struct fragment*>(extra->fragments->items[j]);

				sp_vec_push(static_cast<struct sp_vec*>(sp_map_setdefault(cells, sp_int_str(f->column_index),
							      sp_vec_new())), f);
			}
		}

		/*
		 * The canonical unit for a table row is the row, so a cell inherits
		 * the row's provenance when its own text is too short to match on
		 * its own.
		 */

		groups = sp_map_values(cells);
		for (size_t j = 0; j < groups->len; j++)
			sp_vec_extend(all, static_cast<const struct sp_vec*>(groups->items[j]));
		sp_vec_sort(all, by_y0_x0, NULL);
		parts = sp_strv_new();
		for (size_t j = 0; j < all->len; j++)
			sp_strv_push(parts, ((struct fragment *)all->items[j])->text);
		row_text = normalize(sp_join(" ", parts));
		row_sources = sources_for(row_text, ctx->entries);

		keys = sp_map_keys(cells);
		{
			struct sp_vec *ordered = sp_vec_new();

			for (size_t j = 0; j < keys->len; j++)
				sp_vec_push(ordered, (void *)keys->items[j]);
			sp_vec_sort(ordered, key_by_number, NULL);
			for (size_t j = 0; j < ordered->len; j++)
				keys->items[j] = static_cast<const char*>(ordered->items[j]);
		}

		for (size_t k = 0; k < keys->len; k++) {
			struct sp_vec *members = static_cast<struct sp_vec*>(sp_map_get(cells, keys->items[k]));
			int64_t column_index = sp_to_int(keys->items[k]);
			struct standard_structure_standard_table_cell *cell;
			struct sp_strv *texts = sp_strv_new(), *direct;
			double cbox[4] = { INFINITY, INFINITY, -INFINITY, -INFINITY };
			const struct fragment *head;
			bool aligned, multi = false;
			int64_t span;
			char *text;

			sp_vec_sort(members, by_y0_x0, NULL);
			for (size_t j = 0; j < members->len; j++) {
				const struct fragment *m = static_cast<const struct fragment*>(members->items[j]);

				sp_strv_push(texts, m->text);
				cbox[0] = fmin(cbox[0], m->x0);
				cbox[1] = fmin(cbox[1], m->y0);
				cbox[2] = fmax(cbox[2], m->x1);
				cbox[3] = fmax(cbox[3], m->y1);
			}

			text = normalize(sp_join(" ", texts));
			span = span_of(members, centres, nc, tolerance, &aligned);
			cell = standard_structure_standard_table_cell_new();

			if (span > 1 && !aligned)
				sp_strv_push(cell->warnings, "ambiguous_cell_span");

			head = static_cast<const struct fragment*>(members->items[0]);
			for (size_t j = 0; j < members->len; j++) {
				if (((struct fragment *)members->items[j])->y0 != head->y0)
					multi = true;
			}

			if (members->len > 1 && multi)
				sp_strv_push(cell->warnings, "multi_line_cell");

			direct = sources_for(text, ctx->entries);
			cell->cell_id = identifier(
				"cel", spv_list_of(9, spv_str(ctx->standard_id),
						   spv_str(ctx->revision),
						   spv_str(ctx->corpus_fingerprint),
						   spv_str(ctx->layout_fingerprint),
						   spv_int(ctx->page), spv_int((int64_t)row_index),
						   spv_int(column_index), rounded2(cbox),
						   spv_str(text)));
			cell->row_index = (int64_t)row_index;
			cell->column_index = column_index;
			cell->page = ctx->page;
			for (int b = 0; b < 4; b++)
				cell->bbox[b] = round_to(cbox[b], 3);
			cell->text = text;
			cell->source_ids = direct;
			cell->colspan_candidate = span;
			cell->provenance = direct->len ? PROVENANCE_QUALITY_DIRECT_TEXT_MATCH
						       : PROVENANCE_QUALITY_UNRESOLVED;
			cell->semantic = !sp_empty(sp_strip(text)) &&
					 !sp_re_match_p(PUNCTUATION_ONLY, 0, text);
			sp_vec_push(row_cells, cell);
			sp_strv_extend(supporting, direct);
		}

		for (size_t j = 0; j < row_cells->len; j++) {
			const struct standard_structure_standard_table_cell *cell =
				static_cast<const struct standard_structure_standard_table_cell*>(row_cells->items[j]);

			sp_set_add(columns_seen, sp_int_str(cell->column_index));
		}

		if (sp_set_len(columns_seen) != row_cells->len)
			sp_strv_push(row_warnings, "overlapping_cells");

		inherited = sp_strv_copy(row_sources);
		for (size_t j = 0; j < row_cells->len; j++) {
			const struct standard_structure_standard_table_cell *cell =
				static_cast<const struct standard_structure_standard_table_cell*>(row_cells->items[j]);

			sp_strv_extend(inherited, cell->source_ids);
		}
		inherited = sp_strv_unique(inherited);

		if (inherited->len) {
			for (size_t j = 0; j < row_cells->len; j++) {
				struct standard_structure_standard_table_cell *cell =
					static_cast<struct standard_structure_standard_table_cell*>(row_cells->items[j]);

				if (cell->source_ids->len)
					continue;

				cell = copy_cell(cell);
				cell->source_ids = inherited;
				cell->provenance = PROVENANCE_QUALITY_ROW_INHERITED;
				row_cells->items[j] = cell;
			}
		} else {
			sp_strv_push(row_warnings, "source_mapping_partial");
		}

		sp_strv_extend(supporting, inherited);
		row = standard_table_row_new();
		row->row_index = (int64_t)row_index;
		row->page = ctx->page;
		row->bbox[0] = INFINITY;
		row->bbox[1] = group->band->y0;
		row->bbox[2] = -INFINITY;
		row->bbox[3] = group->band->y1;
		for (size_t j = 0; j < row_cells->len; j++) {
			const struct standard_structure_standard_table_cell *c =
				static_cast<const struct standard_structure_standard_table_cell*>(row_cells->items[j]);

			row->bbox[0] = fmin(row->bbox[0], c->bbox[0]);
			row->bbox[2] = fmax(row->bbox[2], c->bbox[2]);
			row->bbox[3] = fmax(row->bbox[3], c->bbox[3]);
		}
		row->cells = row_cells;
		sp_strv_push(row->evidence, sp_fmt("%zu cells", row_cells->len));
		row->warnings = row_warnings;
		sp_vec_push(rows, row);
	}

	if (rows->len < MIN_ROWS)
		return NULL;

	grid = sp_vec_new();
	for (size_t r = 0; r < rows->len; r++) {
		struct sp_strv *line = sp_strv_new();

		for (size_t c = 0; c < nc; c++)
			sp_strv_push(line, "");
		sp_vec_push(grid, line);
	}

	for (size_t r = 0; r < rows->len; r++) {
		const struct standard_table_row *row = static_cast<const struct standard_table_row*>(rows->items[r]);

		for (size_t j = 0; j < row->cells->len; j++) {
			const struct standard_structure_standard_table_cell *cell =
				static_cast<const struct standard_structure_standard_table_cell*>(row->cells->items[j]);
			struct sp_strv *line = static_cast<struct sp_strv*>(grid->items[row->row_index]);

			if (0 <= cell->column_index && cell->column_index < (int64_t)nc)
				line->items[cell->column_index] = cell->text;
		}
	}

	header = looks_like_header(static_cast<const struct sp_strv*>(grid->items[0]), grid);
	first_row = SP_NEW(struct standard_table_row);
	*first_row = *(struct standard_table_row *)rows->items[0];
	first_row->header_candidate = header;
	first_row->evidence = sp_strv_copy(first_row->evidence);
	sp_strv_push(first_row->evidence, "first row of the region");
	rows->items[0] = first_row;

	if (header != HEADER_CANDIDATE_TRUE)
		sp_strv_push(warnings, "missing_header");

	if (bullet_led(grid))
		sp_strv_push(warnings, "list_not_table");

	figure_caption = caption_for(region, ctx->bands, ctx->entries, page_height, "FIGURE");
	table_caption = caption_for(region, ctx->bands, ctx->entries, page_height, "TABLE");

	if (figure_caption->len && !table_caption->len)
		sp_strv_push(warnings, "figure_region");

	for (size_t c = 0; c < nc; c++) {
		size_t filled = 0;

		for (size_t r = 0; r < grid->len; r++) {
			if (!sp_empty(((struct sp_strv *)grid->items[r])->items[c]))
				filled++;
		}

		if ((double)filled / (double)grid->len < 0.34) {
			sp_strv_push(warnings, "unstable_columns");
			break;
		}
	}

	if (grouped->len >= 3) {
		size_t np = grouped->len - 1;
		double *pitches = SP_NEW_N(double, np);

		for (size_t i = 0; i < np; i++) {
			const struct grouped_row *earlier = static_cast<const struct grouped_row*>(grouped->items[i]);
			const struct grouped_row *later = static_cast<const struct grouped_row*>(grouped->items[i + 1]);

			pitches[i] = later->band->y0 - earlier->band->y1;
		}

		if (pstdev(pitches, np) > fmax(median(pitches, np), 1.0))
			sp_strv_push(warnings, "irregular_rows");
	}

	any = false;
	for (size_t r = 0; r < rows->len && !any; r++) {
		const struct standard_table_row *row = static_cast<const struct standard_table_row*>(rows->items[r]);

		for (size_t j = 0; j < row->cells->len; j++) {
			const struct standard_structure_standard_table_cell *cell =
				static_cast<const struct standard_structure_standard_table_cell*>(row->cells->items[j]);

			if (sp_strv_contains(cell->warnings, "ambiguous_cell_span"))
				any = true;
		}
	}

	if (any)
		sp_strv_push(warnings, "ambiguous_cell_span");

	any = false;
	for (size_t r = 0; r < rows->len; r++) {
		if (sp_strv_contains(((struct standard_table_row *)rows->items[r])->warnings,
				     "overlapping_cells"))
			any = true;
	}

	if (any)
		sp_strv_push(warnings, "overlapping_cells");

	any = false;
	for (size_t r = 0; r < rows->len; r++) {
		const struct standard_table_row *row = static_cast<const struct standard_table_row*>(rows->items[r]);

		for (size_t j = 0; j < row->cells->len; j++) {
			const struct standard_structure_standard_table_cell *cell =
				static_cast<const struct standard_structure_standard_table_cell*>(row->cells->items[j]);

			if (cell->semantic && !cell->source_ids->len)
				any = true;
		}
	}

	if (any)
		sp_strv_push(warnings, "source_mapping_partial");

	box[0] = box[1] = INFINITY;
	box[2] = box[3] = -INFINITY;
	for (size_t r = 0; r < rows->len; r++) {
		const struct standard_table_row *row = static_cast<const struct standard_table_row*>(rows->items[r]);

		box[0] = fmin(box[0], row->bbox[0]);
		box[1] = fmin(box[1], row->bbox[1]);
		box[2] = fmax(box[2], row->bbox[2]);
		box[3] = fmax(box[3], row->bbox[3]);
	}

	/*
	 * Auto-accept is deliberately narrow. Without a caption or a header row a
	 * regular block of labels, a diagram or a bulleted list, looks exactly
	 * like a small table, so it goes to review instead.
	 */

	vouched = table_caption->len ||
		  (header == HEADER_CANDIDATE_TRUE && rows->len >= MIN_AUTO_ROWS);

	if (!warnings->len && !vouched)
		sp_strv_push(evidence, "no caption, and too few rows to accept on shape alone");

	grid_val = spv_list();
	for (size_t r = 0; r < grid->len; r++)
		spv_append(grid_val, spv_from_strv(static_cast<const struct sp_strv*>(grid->items[r])));

	table = standard_table_candidate_new();
	table->table_id = identifier(
		"tbl", spv_list_of(7, spv_str(ctx->standard_id), spv_str(ctx->revision),
				   spv_str(ctx->corpus_fingerprint),
				   spv_str(ctx->layout_fingerprint), spv_int(ctx->page),
				   rounded2(box), grid_val));
	region_sources = sp_strv_unique(supporting);

	if (0 < region_sources->len && region_sources->len <= MAX_REGION_SOURCES) {
		for (size_t r = 0; r < rows->len; r++) {
			struct standard_table_row *row = SP_NEW(struct standard_table_row);

			*row = *(struct standard_table_row *)rows->items[r];
			row->cells = sp_vec_copy(row->cells);
			for (size_t j = 0; j < row->cells->len; j++) {
				struct standard_structure_standard_table_cell *cell =
					static_cast<struct standard_structure_standard_table_cell*>(row->cells->items[j]);

				if (cell->source_ids->len || !cell->semantic)
					continue;

				cell = copy_cell(cell);
				cell->source_ids = region_sources;
				cell->provenance = PROVENANCE_QUALITY_TABLE_REGION_INHERITED;
				row->cells->items[j] = cell;
			}
			rows->items[r] = row;
		}
	}

	table->schema_version = STANDARD_STRUCTURE_STRUCTURE_SCHEMA_VERSION;
	table->standard_id = ctx->standard_id;
	table->revision = ctx->revision;
	table->corpus_fingerprint = ctx->corpus_fingerprint;
	table->layout_fingerprint = ctx->layout_fingerprint;
	table->structure_extractor_version = STANDARD_STRUCTURE_STRUCTURE_EXTRACTOR_VERSION;
	table->page_start = ctx->page;
	table->page_end = ctx->page;
	for (int b = 0; b < 4; b++)
		table->bbox[b] = round_to(box[b], 3);
	table->row_count = (int64_t)rows->len;
	table->column_count = (int64_t)nc;
	table->rows = rows;
	table->caption_source_ids = table_caption;
	table->supporting_source_ids = region_sources;
	table->evidence = evidence;
	table->warnings = sp_strv_unique(warnings);
	table->geometry_status = (!warnings->len && vouched) ? GEOMETRY_STATUS_AUTO_GEOMETRY_OK
							      : GEOMETRY_STATUS_NEEDS_REVIEW;

	return table;
}

/**
 * @brief Gives the typical left edge of each column of a table.
 *
 * @param table  Table.
 * @param n      Receives the number of columns.
 * @return The median left edge of each column, in column order.
 */

static double *column_positions(const struct standard_table_candidate *table, size_t *n)
{
	struct sp_map *columns = sp_map_new();	/* column index -> left edges (double *) */
	struct sp_strv *keys;
	struct sp_vec *ordered = sp_vec_new();
	double *out;

	for (size_t r = 0; r < table->rows->len; r++) {
		const struct standard_table_row *row = static_cast<const struct standard_table_row*>(table->rows->items[r]);

		for (size_t j = 0; j < row->cells->len; j++) {
			const struct standard_structure_standard_table_cell *cell =
				static_cast<const struct standard_structure_standard_table_cell*>(row->cells->items[j]);

			sp_vec_push(static_cast<struct sp_vec*>(sp_map_setdefault(columns, sp_int_str(cell->column_index),
						      sp_vec_new())), (void *)&cell->bbox[0]);
		}
	}

	keys = sp_map_keys(columns);
	for (size_t i = 0; i < keys->len; i++)
		sp_vec_push(ordered, (void *)keys->items[i]);
	sp_vec_sort(ordered, key_by_number, NULL);

	*n = ordered->len;
	out = SP_NEW_N(double, ordered->len ? ordered->len : 1);
	for (size_t i = 0; i < ordered->len; i++) {
		struct sp_vec *edges = static_cast<struct sp_vec*>(sp_map_get(columns, static_cast<const char*>(ordered->items[i])));
		double *values = SP_NEW_N(double, edges->len);

		for (size_t j = 0; j < edges->len; j++)
			values[j] = *(double *)edges->items[j];
		out[i] = median(values, edges->len);
	}

	return out;
}

/**
 * @brief Finds the size box of a page of the layout artifact.
 *
 * @param artifact  Layout artifact.
 * @param page      Page number.
 * @return The size, a list of four numbers; NULL with a pending error.
 * @exception StandardStructureError when the artifact has no such page.
 * @exception KeyError when a page lacks its number or size.
 */

static sp_val *page_size(const sp_val *artifact, int64_t page)
{
	sp_val *entry;

	SPV_LIST_FOREACH(spv_get(artifact, "pages"), entry) {
		sp_val *number = require(entry, "page");

		if (!number && sp_err())
			return NULL;

		if (spv_is_number(number) && spv_as_float(number, 0.0) == (double)page) {
			sp_val *size = require(entry, "size");

			if (!size && sp_err())
				return NULL;

			return size;
		}
	}

	return static_cast<sp_val*>(sp_raise(&StandardStructureError, "layout artifact has no page %lld",
			(long long)page));
}

/**
 * @brief Proposes, never merges, the tables that continue on the next page.
 *
 * @param tables    Tables found (struct standard_table_candidate *).
 * @param artifact  Layout artifact.
 * @return The continuation links (struct standard_table_continuation *); NULL
 *         with a pending error.
 * @exception StandardStructureError when a table's page is not in the artifact.
 */

static struct sp_vec *continuations_of(const struct sp_vec *tables, const sp_val *artifact)
{
	struct sp_map *by_page = sp_map_new();
	struct sp_vec *found = sp_vec_new();

	for (size_t i = 0; i < tables->len; i++) {
		struct standard_table_candidate *table = static_cast<struct standard_table_candidate*>(tables->items[i]);

		sp_vec_push(static_cast<struct sp_vec*>(sp_map_setdefault(by_page, sp_int_str(table->page_start), sp_vec_new())),
			    table);
	}

	for (size_t i = 0; i < tables->len; i++) {
		const struct standard_table_candidate *table = static_cast<const struct standard_table_candidate*>(tables->items[i]);
		struct sp_vec *next;
		sp_val *size = page_size(artifact, table->page_start);

		if (!size)
			return NULL;

		if (table->bbox[3] < spv_as_float(spv_at(size, 3), 0.0) * PAGE_BOTTOM_SHARE)
			continue;

		next = static_cast<struct sp_vec*>(sp_map_get(by_page, sp_int_str(table->page_end + 1)));
		for (size_t j = 0; next && j < next->len; j++) {
			const struct standard_table_candidate *other = static_cast<const struct standard_table_candidate*>(next->items[j]);
			struct standard_table_continuation *link;
			sp_val *next_size = page_size(artifact, other->page_start), *own_size;
			double *here, *there, tolerance, worst = 0;
			size_t nh, nt, nd;
			bool repeated;

			if (!next_size)
				return NULL;

			if (other->bbox[1] >
			    spv_as_float(spv_at(next_size, 3), 0.0) * PAGE_TOP_SHARE)
				continue;

			if (other->column_count != table->column_count)
				continue;

			here = column_positions(table, &nh);
			there = column_positions(other, &nt);
			own_size = page_size(artifact, table->page_start);
			if (!own_size)
				return NULL;

			tolerance = spv_as_float(spv_at(own_size, 2), 0.0) * 0.02;
			nd = nh < nt ? nh : nt;
			for (size_t k = 0; k < nd; k++)
				worst = fmax(worst, fabs(here[k] - there[k]));

			if (nd == 0 || worst > tolerance)
				continue;

			link = standard_table_continuation_new();
			link->from_table_id = table->table_id;
			link->to_table_id = other->table_id;
			sp_strv_push(link->evidence, "table reaches the bottom of its page");
			sp_strv_push(link->evidence,
				     "next table begins at the top of the following page");
			sp_strv_push(link->evidence,
				     sp_fmt("%zu column positions agree within %.1fpt", nd, worst));

			{
				const struct standard_table_row *a = static_cast<const struct standard_table_row*>(table->rows->items[0]);
				const struct standard_table_row *b = static_cast<const struct standard_table_row*>(other->rows->items[0]);

				repeated = a->cells->len == b->cells->len;
				for (size_t k = 0; repeated && k < a->cells->len; k++) {
					const struct standard_structure_standard_table_cell *x =
						static_cast<const struct standard_structure_standard_table_cell*>(a->cells->items[k]);
					const struct standard_structure_standard_table_cell *y =
						static_cast<const struct standard_structure_standard_table_cell*>(b->cells->items[k]);

					repeated = sp_streq(x->text, y->text);
				}
			}

			if (repeated)
				sp_strv_push(link->evidence,
					     "header row repeated on the continuation");
			else
				sp_strv_push(link->warnings, "continuation_uncertain");

			sp_vec_push(found, link);
		}
	}

	return found;
}

/**
 * @brief Finds bit-position geometry in a table: a run of consecutive integer
 *        labels and what spans them.
 *
 * @param table  Table to inspect.
 * @return The candidate, or NULL when no row is a run of bit labels.
 */

static struct standard_bitfield_candidate *bitfield_for(
	const struct standard_table_candidate *table)
{
	for (size_t r = 0; r < table->rows->len; r++) {
		const struct standard_table_row *row = static_cast<const struct standard_table_row*>(table->rows->items[r]);
		struct sp_strv *values = sp_strv_new();
		const double **boxes = SP_NEW_N(const double *, table->column_count + 1);
		struct sp_vec *bit_labels = sp_vec_new(), *spans = sp_vec_new();
		struct standard_bitfield_candidate *candidate;
		const struct standard_bit_label *first, *last;
		int64_t start, end;

		for (int64_t c = 0; c < table->column_count; c++)
			sp_strv_push(values, "");

		for (size_t j = 0; j < row->cells->len; j++) {
			const struct standard_structure_standard_table_cell *cell =
				static_cast<const struct standard_structure_standard_table_cell*>(row->cells->items[j]);

			if (0 <= cell->column_index && cell->column_index < table->column_count) {
				values->items[cell->column_index] = cell->text;
				boxes[cell->column_index] = cell->bbox;
			}
		}

		if (!bit_label_run(values, &start, &end))
			continue;

		for (int64_t index = start; index < end; index++) {
			struct standard_bit_label *label;

			if (!is_integer(values->items[index]) || !boxes[index])
				continue;

			label = standard_bit_label_new();
			label->value = int_of(values->items[index]);
			label->column_index = index;
			memcpy(label->bbox, boxes[index], sizeof(label->bbox));
			sp_vec_push(bit_labels, label);
		}

		if (bit_labels->len < MIN_BIT_LABELS)
			continue;

		for (size_t o = 0; o < table->rows->len; o++) {
			const struct standard_table_row *other = static_cast<const struct standard_table_row*>(table->rows->items[o]);

			if (other->row_index == row->row_index)
				continue;

			for (size_t j = 0; j < other->cells->len; j++) {
				const struct standard_structure_standard_table_cell *cell =
					static_cast<const struct standard_structure_standard_table_cell*>(other->cells->items[j]);
				sp_val *covered = spv_list();
				struct standard_bitfield_span *span;

				for (size_t k = 0; k < bit_labels->len; k++) {
					const struct standard_bit_label *label =
						static_cast<const struct standard_bit_label*>(bit_labels->items[k]);
					double middle = (label->bbox[0] + label->bbox[2]) / 2;

					if (cell->bbox[0] <= middle && middle <= cell->bbox[2])
						spv_append(covered, spv_int(label->value));
				}

				if (spv_len(covered) < 2)
					continue;

				span = standard_bitfield_span_new();
				span->text = cell->text;
				span->row_index = cell->row_index;
				memcpy(span->bbox, cell->bbox, sizeof(span->bbox));
				span->covered_labels = covered;
				span->source_ids = cell->source_ids;
				span->warnings = cell->warnings;
				sp_vec_push(spans, span);
			}
		}

		first = static_cast<const struct standard_bit_label*>(bit_labels->items[0]);
		last = static_cast<const struct standard_bit_label*>(bit_labels->items[bit_labels->len - 1]);
		candidate = standard_bitfield_candidate_new();
		candidate->bitfield_id = identifier(
			"bit", spv_list_of(2, spv_str(table->table_id), spv_int(row->row_index)));
		candidate->table_id = table->table_id;
		candidate->page = table->page_start;
		candidate->label_row_index = row->row_index;
		candidate->bit_labels = bit_labels;
		candidate->spans = spans;
		sp_strv_push(candidate->evidence,
			     sp_fmt("%zu consecutive integer labels", bit_labels->len));
		sp_strv_push(candidate->evidence, first->value > last->value ? "descending"
									     : "ascending");
		sp_strv_push(candidate->evidence,
			     sp_fmt("%zu cells span more than one label", spans->len));
		if (!spans->len)
			sp_strv_push(candidate->warnings, "no cell spans a label range");

		return candidate;
	}

	return NULL;
}

/**
 * @brief Proposes table and bitfield geometry for one revision. Reads only.
 *
 * @param units               Canonical units of the revision
 *                            (struct standard_document_unit *).
 * @param artifact            Layout artifact of the same revision, a dict.
 * @param standard_id         Standard the units belong to.
 * @param revision            Revision of that standard.
 * @param corpus_fingerprint  Fingerprint of the corpus the units come from.
 * @return The proposed structures; NULL with a pending error on failure.
 * @exception StandardStructureError when the artifact has no pages or no
 *            fingerprint.
 * @exception KeyError when a page, block or line of the artifact lacks a key.
 */

struct standard_structure_set *standard_structure_extract_structures(
	const struct sp_vec *units, const sp_val *artifact, const char *standard_id,
	const char *revision, const char *corpus_fingerprint)
{
	struct standard_structure_set *result = standard_structure_set_new();
	struct sp_map *sources, *onward;
	struct sp_vec *tables = sp_vec_new(), *continuations;
	sp_val *layout_fingerprint, *page;

	if (!spv_is_dict(artifact) || !spv_truthy(spv_get(artifact, "pages")))
		return static_cast<struct standard_structure_set*>(sp_raise(&StandardStructureError, "layout artifact has no pages"));

	layout_fingerprint = spv_get(artifact, "layout_fingerprint");
	if (!spv_is_str(layout_fingerprint))
		return static_cast<struct standard_structure_set*>(sp_raise(&StandardStructureError, "layout artifact has no fingerprint"));

	sources = page_sources(units);

	SPV_LIST_FOREACH(spv_get(artifact, "pages"), page) {
		struct sp_vec *fragments, *bands, *regions, *entries;
		struct sp_set *excluded;
		struct build_context ctx;
		sp_val *number, *size;

		fragments = page_fragments(page);
		if (!fragments)
			return NULL;

		bands = bands_of(fragments);
		number = require(page, "page");
		if (!number && sp_err())
			return NULL;

		entries = static_cast<struct sp_vec*>(sp_map_get(sources, sp_int_str(spv_as_int(number, 0))));
		excluded = not_table_rows(units, spv_as_int(number, 0));
		regions = regions_of(bands, excluded);
		if (!regions->len)
			continue;

		size = require(page, "size");
		if (!size && sp_err())
			return NULL;

		ctx.page = spv_as_int(number, 0);
		ctx.page_size = size;
		ctx.bands = bands;
		ctx.entries = entries;
		ctx.standard_id = standard_id;
		ctx.revision = revision;
		ctx.corpus_fingerprint = corpus_fingerprint;
		ctx.layout_fingerprint = spv_as_str(layout_fingerprint);

		for (size_t i = 0; i < regions->len; i++) {
			struct standard_table_candidate *table =
				build_table(static_cast<const struct sp_vec*>(regions->items[i]), &ctx);

			if (table)
				sp_vec_push(tables, table);
		}
	}

	continuations = continuations_of(tables, artifact);
	if (!continuations)
		return NULL;

	onward = sp_map_new();
	for (size_t i = 0; i < continuations->len; i++) {
		const struct standard_table_continuation *link = static_cast<const struct standard_table_continuation*>(continuations->items[i]);

		sp_strv_push(static_cast<struct sp_strv*>(sp_map_setdefault(onward, link->from_table_id, sp_strv_new())),
			     link->to_table_id);
	}

	for (size_t i = 0; i < tables->len; i++) {
		struct standard_table_candidate *table = SP_NEW(struct standard_table_candidate);
		struct sp_strv *ids;

		*table = *(struct standard_table_candidate *)tables->items[i];
		ids = static_cast<struct sp_strv*>(sp_map_get(onward, table->table_id));
		table->continuation_ids = ids ? sp_strv_copy(ids) : sp_strv_new();
		sp_vec_push(result->tables, table);
	}

	for (size_t i = 0; i < result->tables->len; i++) {
		struct standard_bitfield_candidate *item = bitfield_for(static_cast<const struct standard_table_candidate*>(result->tables->items[i]));

		if (item)
			sp_vec_push(result->bitfields, item);
	}

	result->continuations = continuations;

	return result;
}

/**
 * @brief Tells whether some ordered integers are sorted ascending.
 *
 * @param values  The integers.
 * @param n       How many.
 * @return true when sorted.
 */

static bool is_sorted(const int64_t *values, size_t n)
{
	for (size_t i = 1; i < n; i++) {
		if (values[i] < values[i - 1])
			return false;
	}

	return true;
}

/**
 * @brief Checks one box of a table against its page.
 *
 * @param box     The box.
 * @param width   Width of the page.
 * @param height  Height of the page.
 * @return 0, or -1 with a pending error.
 * @exception StandardStructureError when the box is not finite, inverted or
 *            off its page.
 */

static int check_box(const double box[4], double width, double height)
{
	for (int i = 0; i < 4; i++) {
		if (!isfinite(box[i]))
			return SP_RAISE_INT(&StandardStructureError, "bbox is not finite");
	}

	if (box[2] < box[0] || box[3] < box[1])
		return SP_RAISE_INT(&StandardStructureError, "bbox is inverted");

	if (box[0] < -1 || box[1] < -1 || box[2] > width + 1 || box[3] > height + 1)
		return SP_RAISE_INT(&StandardStructureError, "bbox falls outside its page");

	return 0;
}

/**
 * @brief Tells whether every id of a list is in a set.
 *
 * @param ids    Ids to check.
 * @param known  Known ids.
 * @return true when they all are.
 */

static bool all_known(const struct sp_strv *ids, const struct sp_set *known)
{
	for (size_t i = 0; ids && i < ids->len; i++) {
		if (!sp_set_has(known, ids->items[i]))
			return false;
	}

	return true;
}

/**
 * @brief Checks geometry and provenance integrity. Not normative compliance.
 *
 * @param structures  Structures to check.
 * @param artifact    Layout artifact they were derived from, a dict.
 * @param source_ids  Every source id of the corpus.
 * @return 0, or -1 with a pending error.
 * @exception StandardStructureError when a box is not finite, inverted or
 *            off its page, rows or columns are out of order, a source or a
 *            table is unknown, or bit labels are not a consecutive run.
 */

int standard_structure_validate_structures(const struct standard_structure_set *structures,
					   const sp_val *artifact,
					   const struct sp_set *source_ids)
{
	struct sp_map *pages = sp_map_new();	/* page number -> size sp_val */
	struct sp_set *known = sp_set_new();
	sp_val *entry;

	SPV_LIST_FOREACH(spv_get(artifact, "pages"), entry) {
		sp_val *number = require(entry, "page"), *size;

		if (!number && sp_err())
			return -1;

		size = require(entry, "size");
		if (!size && sp_err())
			return -1;

		sp_map_set(pages, sp_int_str(spv_as_int(number, 0)), size);
	}

	for (size_t i = 0; i < structures->tables->len; i++) {
		const struct standard_table_candidate *table = static_cast<const struct standard_table_candidate*>(structures->tables->items[i]);

		sp_set_add(known, table->table_id);
	}

	for (size_t i = 0; i < structures->tables->len; i++) {
		const struct standard_table_candidate *table = static_cast<const struct standard_table_candidate*>(structures->tables->items[i]);
		sp_val *size;
		double width, height;
		int64_t *indexes;

		if (!sp_map_has(pages, sp_int_str(table->page_start)) ||
		    !sp_map_has(pages, sp_int_str(table->page_end)))
			return SP_RAISE_INT(&StandardStructureError,
					    "table references a page that does not exist");

		size = static_cast<sp_val*>(sp_map_get(pages, sp_int_str(table->page_start)));
		width = spv_as_float(spv_at(size, 2), 0.0);
		height = spv_as_float(spv_at(size, 3), 0.0);

		if (check_box(table->bbox, width, height) < 0)
			return -1;

		for (size_t r = 0; r < table->rows->len; r++) {
			const struct standard_table_row *row = static_cast<const struct standard_table_row*>(table->rows->items[r]);

			if (check_box(row->bbox, width, height) < 0)
				return -1;
		}

		for (size_t r = 0; r < table->rows->len; r++) {
			const struct standard_table_row *row = static_cast<const struct standard_table_row*>(table->rows->items[r]);

			for (size_t j = 0; j < row->cells->len; j++) {
				const struct standard_structure_standard_table_cell *cell =
					static_cast<const struct standard_structure_standard_table_cell*>(row->cells->items[j]);

				if (check_box(cell->bbox, width, height) < 0)
					return -1;
			}
		}

		indexes = SP_NEW_N(int64_t, table->rows->len + 1);
		for (size_t r = 0; r < table->rows->len; r++) {
			const struct standard_table_row *row = static_cast<const struct standard_table_row*>(table->rows->items[r]);

			indexes[r] = row->row_index;
		}

		if (!is_sorted(indexes, table->rows->len))
			return SP_RAISE_INT(&StandardStructureError, "rows are not in order");

		for (size_t r = 0; r < table->rows->len; r++) {
			const struct standard_table_row *row = static_cast<const struct standard_table_row*>(table->rows->items[r]);
			int64_t *columns = SP_NEW_N(int64_t, row->cells->len + 1);

			for (size_t j = 0; j < row->cells->len; j++)
				columns[j] = ((struct standard_structure_standard_table_cell *)
						      row->cells->items[j])->column_index;

			if (!is_sorted(columns, row->cells->len))
				return SP_RAISE_INT(&StandardStructureError,
						    "columns are not in order");

			for (size_t j = 0; j < row->cells->len; j++) {
				const struct standard_structure_standard_table_cell *cell =
					static_cast<const struct standard_structure_standard_table_cell*>(row->cells->items[j]);

				if (!all_known(cell->source_ids, source_ids))
					return SP_RAISE_INT(&StandardStructureError,
							    "cell cites an unknown source");
			}
		}

		if (!all_known(table->supporting_source_ids, source_ids))
			return SP_RAISE_INT(&StandardStructureError,
					    "table cites an unknown source");

		if (!all_known(table->caption_source_ids, source_ids))
			return SP_RAISE_INT(&StandardStructureError,
					    "caption cites an unknown source");

		if (!all_known(table->continuation_ids, known))
			return SP_RAISE_INT(&StandardStructureError,
					    "continuation names an unknown table");
	}

	for (size_t i = 0; i < structures->continuations->len; i++) {
		const struct standard_table_continuation *link =
			static_cast<const struct standard_table_continuation*>(structures->continuations->items[i]);

		if (!sp_set_has(known, link->from_table_id) ||
		    !sp_set_has(known, link->to_table_id))
			return SP_RAISE_INT(&StandardStructureError,
					    "continuation names an unknown table");
	}

	for (size_t i = 0; i < structures->bitfields->len; i++) {
		const struct standard_bitfield_candidate *bitfield =
			static_cast<const struct standard_bitfield_candidate*>(structures->bitfields->items[i]);
		int64_t step = 0;

		if (!sp_set_has(known, bitfield->table_id))
			return SP_RAISE_INT(&StandardStructureError,
					    "bitfield names an unknown table");

		for (size_t k = 0; k + 1 < bitfield->bit_labels->len; k++) {
			const struct standard_bit_label *a = static_cast<const struct standard_bit_label*>(bitfield->bit_labels->items[k]);
			const struct standard_bit_label *b = static_cast<const struct standard_bit_label*>(bitfield->bit_labels->items[k + 1]);
			int64_t d = b->value - a->value;

			if ((d != 1 && d != -1) || (k > 0 && d != step))
				return SP_RAISE_INT(&StandardStructureError,
						    "bit labels are not a consecutive run");

			step = d;
		}
	}

	return 0;
}

/**
 * @brief Lists the text-bearing cells that carry no canonical source at all.
 *
 * @param table  Table to inspect.
 * @return The cells, in row then column order
 *         (struct standard_structure_standard_table_cell *).
 */

struct sp_vec *standard_structure_unresolved_semantic_cells(
	const struct standard_table_candidate *table)
{
	struct sp_vec *cells = sp_vec_new();

	for (size_t r = 0; r < table->rows->len; r++) {
		const struct standard_table_row *row = static_cast<const struct standard_table_row*>(table->rows->items[r]);

		for (size_t j = 0; j < row->cells->len; j++) {
			struct standard_structure_standard_table_cell *cell = static_cast<struct standard_structure_standard_table_cell*>(row->cells->items[j]);

			if (cell->semantic && !cell->source_ids->len)
				sp_vec_push(cells, cell);
		}
	}

	return cells;
}

/**
 * @brief Says whether a later phase could promote this geometry to meaning.
 *
 * Provenance is the gate: a semantic cell with no canonical source behind it
 * would become an uncited assertion, so the table stays blocked. Blank and
 * punctuation-only cells are structural and carry no meaning to cite.
 *
 * @param table  Table to judge.
 * @return "BLOCKED_UNRESOLVED_PROVENANCE" or "PROVENANCE_SUFFICIENT".
 */

const char *standard_structure_promotion_state(const struct standard_table_candidate *table)
{
	return standard_structure_unresolved_semantic_cells(table)->len
		       ? "BLOCKED_UNRESOLVED_PROVENANCE"
		       : "PROVENANCE_SUFFICIENT";
}

/**
 * @brief Counts the cells of some tables by provenance quality.
 *
 * @param tables  Tables to count (struct standard_table_candidate *).
 * @return A dict of int: one key per quality met, "UNRESOLVED_SEMANTIC" when
 *         a semantic cell has no source, and "TOTAL" last.
 */

sp_val *standard_structure_provenance_counts(const struct sp_vec *tables)
{
	sp_val *counts = spv_dict();
	int64_t total = 0;

	for (size_t t = 0; t < tables->len; t++) {
		const struct standard_table_candidate *table = static_cast<const struct standard_table_candidate*>(tables->items[t]);

		for (size_t r = 0; r < table->rows->len; r++) {
			const struct standard_table_row *row = static_cast<const struct standard_table_row*>(table->rows->items[r]);

			for (size_t j = 0; j < row->cells->len; j++) {
				const struct standard_structure_standard_table_cell *cell =
					static_cast<const struct standard_structure_standard_table_cell*>(row->cells->items[j]);
				const char *name = provenance_quality_str(cell->provenance);

				spv_set_int(counts, name, spv_get_int(counts, name, 0) + 1);
				if (cell->semantic && !cell->source_ids->len)
					spv_set_int(counts, "UNRESOLVED_SEMANTIC",
						    spv_get_int(counts, "UNRESOLVED_SEMANTIC",
								0) + 1);
			}
		}
	}

	for (size_t i = 0; i < SP_ARRAY_LEN(provenance_quality_names); i++)
		total += spv_get_int(counts, provenance_quality_names[i], 0);

	spv_set_int(counts, "TOTAL", total);

	return counts;
}

/**
 * @brief Fingerprints a structure set together with the extractor that made it.
 *
 * @param structures  Structures to fingerprint.
 * @return 64 lowercase hex digits; NULL with a pending error on failure.
 * @exception ValueError when a box holds a NaN or an infinity.
 */

char *standard_structure_structure_fingerprint(const struct standard_structure_set *structures)
{
	return standard_schema_sha256_json(spv_dict_of(
		"structure_schema_version", spv_int(STANDARD_STRUCTURE_STRUCTURE_SCHEMA_VERSION),
		"structure_extractor_version",
		spv_str(STANDARD_STRUCTURE_STRUCTURE_EXTRACTOR_VERSION),
		"structures", standard_structure_set_to_val(structures), NULL));
}
