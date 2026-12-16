/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

StandardStructureStandardTableCell *StandardStructureStandardTableCell::create()
{
	StandardStructureStandardTableCell *self =
		SP_NEW(StandardStructureStandardTableCell);

	self->source_ids = Strv::create();
	self->colspan_candidate = 1;
	self->rowspan_candidate = 1;
	self->warnings = Strv::create();
	self->provenance = PROVENANCE_QUALITY_UNRESOLVED;
	self->semantic = true;

	return self;
}

/**
 * @brief Serializes a cell, fields in declaration order.
 *
 * @return A dict with one key per field.
 */

sp_val *StandardStructureStandardTableCell::to_val() const
{
	return spv_dict_of("cell_id", spv_str(this->cell_id),
			   "row_index", spv_int(this->row_index),
			   "column_index", spv_int(this->column_index),
			   "page", spv_int(this->page),
			   "bbox", box_val(this->bbox),
			   "text", spv_str(this->text),
			   "source_ids", spv_from_strv(this->source_ids),
			   "colspan_candidate", spv_int(this->colspan_candidate),
			   "rowspan_candidate", spv_int(this->rowspan_candidate),
			   "warnings", spv_from_strv(this->warnings),
			   "provenance", spv_str(provenance_quality_str(this->provenance)),
			   "semantic", spv_bool(this->semantic), NULL);
}

/**
 * @brief Allocates a row holding the defaults.
 *
 * @return The row; its required fields are zero and cells is empty.
 */

StandardTableRow *StandardTableRow::create()
{
	StandardTableRow *self = SP_NEW(StandardTableRow);

	self->cells = Vec::create();
	self->header_candidate = HEADER_CANDIDATE_UNKNOWN;
	self->evidence = Strv::create();
	self->warnings = Strv::create();

	return self;
}

/**
 * @brief Serializes a row and its cells.
 *
 * @return A dict: row_index, page, bbox, cells, header_candidate, evidence,
 *         warnings.
 */

sp_val *StandardTableRow::to_val() const
{
	sp_val *cells = spv_list();

	for (size_t i = 0; i < this->cells->len; i++)
		spv_append(cells,
			   (static_cast<const StandardStructureStandardTableCell*>(this->cells->items[i]))->to_val());

	return spv_dict_of("row_index", spv_int(this->row_index),
			   "page", spv_int(this->page),
			   "bbox", box_val(this->bbox),
			   "cells", cells,
			   "header_candidate",
			   spv_str(header_candidate_str(this->header_candidate)),
			   "evidence", spv_from_strv(this->evidence),
			   "warnings", spv_from_strv(this->warnings), NULL);
}

/**
 * @brief Allocates a zeroed bit label.
 *
 * @return The label.
 */

StandardBitLabel *StandardBitLabel::create()
{
	return SP_NEW(StandardBitLabel);
}

/**
 * @brief Serializes a bit label.
 *
 * @return A dict: value, column_index, bbox.
 */

sp_val *StandardBitLabel::to_val() const
{
	return spv_dict_of("value", spv_int(this->value),
			   "column_index", spv_int(this->column_index),
			   "bbox", box_val(this->bbox), NULL);
}

/**
 * @brief Allocates a span holding the defaults.
 *
 * @return The span; text is NULL and covered_labels an empty list.
 */

StandardBitfieldSpan *StandardBitfieldSpan::create()
{
	StandardBitfieldSpan *self = SP_NEW(StandardBitfieldSpan);

	self->covered_labels = spv_list();
	self->source_ids = Strv::create();
	self->warnings = Strv::create();

	return self;
}

/**
 * @brief Serializes a span.
 *
 * @return A dict: text, row_index, bbox, covered_labels, source_ids, warnings.
 */

sp_val *StandardBitfieldSpan::to_val() const
{
	return spv_dict_of("text", spv_str(this->text),
			   "row_index", spv_int(this->row_index),
			   "bbox", box_val(this->bbox),
			   "covered_labels", spv_copy(this->covered_labels),
			   "source_ids", spv_from_strv(this->source_ids),
			   "warnings", spv_from_strv(this->warnings), NULL);
}

/**
 * @brief Allocates a bitfield candidate holding the defaults.
 *
 * @return The candidate; its identities are NULL and its lists empty.
 */

StandardBitfieldCandidate *StandardBitfieldCandidate::create()
{
	StandardBitfieldCandidate *self = SP_NEW(StandardBitfieldCandidate);

	self->bit_labels = Vec::create();
	self->spans = Vec::create();
	self->evidence = Strv::create();
	self->warnings = Strv::create();
	self->review_status = "UNREVIEWED";

	return self;
}

/**
 * @brief Serializes a bitfield candidate with its labels and spans.
 *
 * @return A dict with one key per field, in declaration order.
 */

sp_val *StandardBitfieldCandidate::to_val() const
{
	sp_val *labels = spv_list(), *spans = spv_list();

	for (size_t i = 0; i < this->bit_labels->len; i++)
		spv_append(labels, (static_cast<const StandardBitLabel*>(this->bit_labels->items[i]))->to_val());

	for (size_t i = 0; i < this->spans->len; i++)
		spv_append(spans, (static_cast<const StandardBitfieldSpan*>(this->spans->items[i]))->to_val());

	return spv_dict_of("bitfield_id", spv_str(this->bitfield_id),
			   "table_id", spv_str(this->table_id),
			   "page", spv_int(this->page),
			   "label_row_index", spv_int(this->label_row_index),
			   "bit_labels", labels,
			   "spans", spans,
			   "evidence", spv_from_strv(this->evidence),
			   "warnings", spv_from_strv(this->warnings),
			   "review_status", spv_str(this->review_status), NULL);
}

/**
 * @brief Allocates a continuation holding the defaults.
 *
 * @return The continuation; its table identities are NULL.
 */

StandardTableContinuation *StandardTableContinuation::create()
{
	StandardTableContinuation *self = SP_NEW(StandardTableContinuation);

	self->evidence = Strv::create();
	self->warnings = Strv::create();

	return self;
}

/**
 * @brief Serializes a continuation.
 *
 * @return A dict: from_table_id, to_table_id, evidence, warnings.
 */

sp_val *StandardTableContinuation::to_val() const
{
	return spv_dict_of("from_table_id", spv_str(this->from_table_id),
			   "to_table_id", spv_str(this->to_table_id),
			   "evidence", spv_from_strv(this->evidence),
			   "warnings", spv_from_strv(this->warnings), NULL);
}

/**
 * @brief Allocates a table candidate holding the defaults.
 *
 * @return The candidate; its required fields are zero and its lists empty.
 */

StandardTableCandidate *StandardTableCandidate::create()
{
	StandardTableCandidate *self = SP_NEW(StandardTableCandidate);

	self->rows = Vec::create();
	self->caption_source_ids = Strv::create();
	self->supporting_source_ids = Strv::create();
	self->continuation_ids = Strv::create();
	self->evidence = Strv::create();
	self->warnings = Strv::create();
	self->geometry_status = GEOMETRY_STATUS_NEEDS_REVIEW;
	self->review_status = "UNREVIEWED";

	return self;
}

/**
 * @brief Serializes a table candidate with its rows and cells.
 *
 * @return A dict with one key per field, in declaration order.
 */

sp_val *StandardTableCandidate::to_val() const
{
	sp_val *rows = spv_list();

	for (size_t i = 0; i < this->rows->len; i++)
		spv_append(rows, (static_cast<const StandardTableRow*>(this->rows->items[i]))->to_val());

	return spv_dict_of(
		"schema_version", spv_int(this->schema_version),
		"table_id", spv_str(this->table_id),
		"standard_id", spv_str(this->standard_id),
		"revision", spv_str(this->revision),
		"corpus_fingerprint", spv_str(this->corpus_fingerprint),
		"layout_fingerprint", spv_str(this->layout_fingerprint),
		"structure_extractor_version", spv_str(this->structure_extractor_version),
		"page_start", spv_int(this->page_start),
		"page_end", spv_int(this->page_end),
		"bbox", box_val(this->bbox),
		"row_count", spv_int(this->row_count),
		"column_count", spv_int(this->column_count),
		"rows", rows,
		"caption_source_ids", spv_from_strv(this->caption_source_ids),
		"supporting_source_ids", spv_from_strv(this->supporting_source_ids),
		"continuation_ids", spv_from_strv(this->continuation_ids),
		"evidence", spv_from_strv(this->evidence),
		"warnings", spv_from_strv(this->warnings),
		"geometry_status", spv_str(geometry_status_str(this->geometry_status)),
		"review_status", spv_str(this->review_status), NULL);
}

/**
 * @brief Lays the table out as text, for an operator to read at a glance.
 *
 * @return One Strv * per row, column_count texts each; a column no
 *         cell of the row occupies holds "".
 */

Vec *StandardTableCandidate::grid() const
{
	Vec *table = Vec::create();

	for (size_t i = 0; i < this->rows->len; i++) {
		const StandardTableRow *row = static_cast<const StandardTableRow*>(this->rows->items[i]);
		Strv *line = Strv::create();

		for (int64_t c = 0; c < this->column_count; c++)
			line->push("");

		for (size_t j = 0; j < row->cells->len; j++) {
			const StandardStructureStandardTableCell *cell =
				static_cast<const StandardStructureStandardTableCell*>(row->cells->items[j]);

			if (0 <= cell->column_index && cell->column_index < this->column_count)
				line->items[cell->column_index] = cell->text;
		}

		table->push(line);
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
	Vec *fragments;	/**< struct fragment * */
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
	Vec *sorted = band->fragments->copy();
	Strv *parts = Strv::create();

	sorted->sort(by_x0, NULL);
	for (size_t i = 0; i < sorted->len; i++)
		parts->push(((struct fragment *)sorted->items[i])->text);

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

static Vec *page_fragments(const sp_val *page)
{
	Vec *fragments = Vec::create();
	sp_val *blocks, *block, *lines, *line, *words, *word, *box;

	blocks = require(page, "blocks");
	if (!blocks && sp_err())
		return NULL;

	SPV_LIST_FOREACH(blocks, block) {
		lines = require(block, "lines");
		if (!lines && sp_err())
			return NULL;

		SPV_LIST_FOREACH(lines, line) {
			Strv *parts = Strv::create();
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

				parts->push(spv_str_or(t, ""));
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
			fragments->push(fragment);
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

static Vec *bands_of(const Vec *fragments)
{
	Vec *bands = Vec::create();
	Vec *sorted;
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
	sorted = fragments->copy();
	sorted->sort(by_y0_x0, NULL);

	for (size_t i = 0; i < sorted->len; i++) {
		struct fragment *fragment = static_cast<struct fragment*>(sorted->items[i]);
		bool placed = false;

		for (size_t j = bands->len; j-- > 0;) {
			struct band *band = static_cast<struct band*>(bands->items[j]);
			double centre = (fragment->y0 + fragment->y1) / 2;

			if (fabs(band_centre(band) - centre) <= tolerance) {
				band->fragments->push(fragment);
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
			band->fragments = Vec::create();
			band->fragments->push(fragment);
			bands->push(band);
		}
	}

	bands->sort(band_by_y0, NULL);

	return bands;
}

/**
 * @brief Gives the typical width of one character on a page.
 *
 * @param fragments  Fragments to measure (struct fragment *).
 * @return The median width per character; 4.0 when nothing has a width.
 */

static double character_width(const Vec *fragments)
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
 * @return The regions, each a Vec * of struct band *.
 */

static Vec *regions_of(const Vec *bands, const Set *excluded)
{
	Vec *runs = Vec::create(), *run = Vec::create(), *regions = Vec::create();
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

		if (Set::has(excluded, band_text(band))) {
			/* A heading or a caption ends the run rather than joining it. */

			if (run->len) {
				runs->push(run);
				run = Vec::create();
			}

			continue;
		}

		if (run->len &&
		    (band->y0 - ((struct band *)run->items[run->len - 1])->y1) > gap_limit) {
			runs->push(run);
			run = Vec::create();
		}

		run->push(band);
	}

	if (run->len)
		runs->push(run);

	for (size_t i = 0; i < runs->len; i++) {
		Vec *trimmed = (static_cast<const Vec*>(runs->items[i]))->copy();
		size_t wide = 0;

		while (trimmed->len &&
		       ((struct band *)trimmed->items[0])->fragments->len < MIN_FRAGMENTS_PER_ROW)
			trimmed->pop(0);

		while (trimmed->len &&
		       ((struct band *)trimmed->items[trimmed->len - 1])->fragments->len <
			       MIN_FRAGMENTS_PER_ROW)
			trimmed->pop(-1);

		for (size_t j = 0; j < trimmed->len; j++) {
			const struct band *band = static_cast<const struct band*>(trimmed->items[j]);

			if (band->fragments->len >= MIN_FRAGMENTS_PER_ROW)
				wide++;
		}

		if (wide >= MIN_ROWS)
			regions->push(trimmed);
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

static double *columns_of(const Vec *region, double tolerance, size_t *n)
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

static void assign_columns(const Vec *region, const double *centres, size_t nc,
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

static int64_t span_of(const Vec *members, const double *centres, size_t nc,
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
	Vec *wrapped;	/**< struct band * */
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

static Vec *merge_wrapped(const Vec *region)
{
	Vec *rows = Vec::create();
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
				last->wrapped->push(band);
				continue;
			}
		}

		row = SP_NEW(struct grouped_row);
		row->band = band;
		row->wrapped = Vec::create();
		rows->push(row);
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
	return !sp_empty(value) && Re::match_p(INTEGER, 0, value);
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
 * @param grid   The whole grid (Strv * per row); rows after the
 *               first are the ones below.
 * @return TRUE when every populated cell is a label and the rows below exist;
 *         UNKNOWN otherwise.
 */

static enum header_candidate looks_like_header(const Strv *cells,
					       const Vec *grid)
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
		const Strv *row = static_cast<const Strv*>(grid->items[r]);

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
 * @param grid  Grid (Strv * per row).
 * @return true when bullets make up enough of the first column.
 */

static bool bullet_led(const Vec *grid)
{
	size_t first = 0, bullets = 0;

	for (size_t r = 0; r < grid->len; r++) {
		const Strv *line = static_cast<const Strv*>(grid->items[r]);

		if (line->len == 0 || sp_empty(line->items[0]))
			continue;

		first++;
		if (Re::match_p(BULLET, 0, line->items[0]))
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

static bool bit_label_run(const Strv *values, int64_t *start, int64_t *end)
{
	bool have_best = false;
	int64_t best0 = 0, best1 = 0, run_start = -1;
	int64_t n = (int64_t)values->len;
	Vec *numbers;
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

	numbers = Vec::create();
	for (int64_t index = best0; index < best1; index++) {
		if (!sp_empty(values->items[index]))
			numbers->push((void *)values->items[index]);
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

StandardStructureSet *StandardStructureSet::create()
{
	StandardStructureSet *self = SP_NEW(StandardStructureSet);

	self->tables = Vec::create();
	self->bitfields = Vec::create();
	self->continuations = Vec::create();

	return self;
}

/**
 * @brief Serializes a structure set.
 *
 * @return A dict: tables, bitfields, continuations.
 */

sp_val *StandardStructureSet::to_val() const
{
	sp_val *tables = spv_list(), *bitfields = spv_list(), *continuations = spv_list();

	for (size_t i = 0; i < this->tables->len; i++)
		spv_append(tables, (static_cast<const StandardTableCandidate*>(this->tables->items[i]))->to_val());

	for (size_t i = 0; i < this->bitfields->len; i++)
		spv_append(bitfields,
			   (static_cast<const StandardBitfieldCandidate*>(this->bitfields->items[i]))->to_val());

	for (size_t i = 0; i < this->continuations->len; i++)
		spv_append(continuations,
			   (static_cast<const StandardTableContinuation*>(this->continuations->items[i]))->to_val());

	return spv_dict_of("tables", tables, "bitfields", bitfields,
			   "continuations", continuations, NULL);
}

/**
 * @brief Indexes the canonical units by page, for provenance lookups.
 *
 * @param units  Units (StandardDocumentUnit *).
 * @return Map of page number text to a Vec * of struct entry *.
 */

static Map *page_sources(const Vec *units)
{
	Map *index = Map::create();

	for (size_t i = 0; i < units->len; i++) {
		const StandardDocumentUnit *unit = static_cast<const StandardDocumentUnit*>(units->items[i]);
		struct entry *entry = SP_NEW(struct entry);

		entry->source_id = unit->source_id;
		entry->text = normalize(unit->text);
		entry->kind = standard_content_type_str(unit->content_type);
		(static_cast<Vec*>(index->setdefault(sp_int_str(unit->page), Vec::create())))->push(entry);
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
 * @param units  Units (StandardDocumentUnit *).
 * @param page   Page to collect for.
 * @return The normalized texts.
 */

static Set *not_table_rows(const Vec *units, int64_t page)
{
	Set *excluded = Set::create();

	for (size_t i = 0; i < units->len; i++) {
		const StandardDocumentUnit *unit = static_cast<const StandardDocumentUnit*>(units->items[i]);

		if (unit->page != page)
			continue;

		if (unit->layout_kind == STANDARD_LAYOUT_KIND_HEADING ||
		    unit->layout_kind == STANDARD_LAYOUT_KIND_FURNITURE ||
		    unit->layout_kind == STANDARD_LAYOUT_KIND_TOC_ENTRY ||
		    unit->content_type == STANDARD_CONTENT_TYPE_TABLE ||
		    unit->content_type == STANDARD_CONTENT_TYPE_FIGURE)
			Set::add(excluded, normalize(unit->text));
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

static Strv *sources_for(const char *text, const Vec *entries)
{
	char *probe = normalize(text);
	size_t probe_len = sp_cplen(probe);
	Strv *found = Strv::create();

	if (sp_empty(probe))
		return found;

	for (size_t i = 0; entries && i < entries->len; i++) {
		const struct entry *entry = static_cast<const struct entry*>(entries->items[i]);

		if (sp_streq(probe, entry->text) ||
		    (probe_len >= 4 && sp_contains(entry->text, probe)) ||
		    (sp_cplen(entry->text) >= 4 && sp_contains(probe, entry->text)))
			found->push(entry->source_id);
	}

	return Strv::unique(found);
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

static Strv *caption_for(const Vec *region, const Vec *bands,
				   const Vec *entries, double page_height,
				   const char *kind)
{
	Map *captions = Map::create();
	Strv *out = Strv::create();
	double top, limit, best_y = 0;
	const char *best = NULL;

	for (size_t i = 0; entries && i < entries->len; i++) {
		const struct entry *entry = static_cast<const struct entry*>(entries->items[i]);

		if (sp_streq(entry->kind, kind))
			captions->set(entry->text, (void *)entry->source_id);
	}

	if (Map::get_len(captions) == 0)
		return out;

	top = ((struct band *)region->items[0])->y0;
	limit = page_height * CAPTION_GAP_SHARE;

	for (size_t i = 0; i < bands->len; i++) {
		const struct band *band = static_cast<const struct band*>(bands->items[i]);
		const char *source_id;

		if (band->y1 > top || (top - band->y1) > limit)
			continue;

		source_id = static_cast<const char*>(captions->get(band_text(band)));
		if (source_id && (!best || band->y1 > best_y)) {
			best_y = band->y1;
			best = source_id;
		}
	}

	if (best)
		out->push(best);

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

static StandardStructureStandardTableCell *copy_cell(
	const StandardStructureStandardTableCell *cell)
{
	StandardStructureStandardTableCell *copy =
		SP_NEW(StandardStructureStandardTableCell);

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
	const Vec *bands;	/**< every band of the page */
	const Vec *entries;	/**< units of the page */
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

static StandardTableCandidate *build_table(const Vec *region,
						    const struct build_context *ctx)
{
	Vec *fragments = Vec::create(), *grouped, *rows = Vec::create(), *grid;
	Strv *warnings = Strv::create(), *evidence = Strv::create();
	Strv *supporting = Strv::create(), *figure_caption, *table_caption;
	Strv *region_sources;
	StandardTableCandidate *table;
	StandardTableRow *first_row;
	enum header_candidate header;
	double tolerance, *centres, box[4];
	size_t nc;
	bool vouched, any;
	sp_val *grid_val;
	double page_height = spv_as_float(spv_at(ctx->page_size, 3), 0.0);

	for (size_t i = 0; i < region->len; i++)
		fragments->extend(((struct band *)region->items[i])->fragments);

	tolerance = fmax(character_width(fragments) * 2.0, 3.0);
	centres = columns_of(region, tolerance, &nc);
	if (nc < 2)
		return NULL;

	assign_columns(region, centres, nc, tolerance);
	grouped = merge_wrapped(region);

	evidence->push(sp_fmt("columns inferred from %zu fragments", fragments->len));
	evidence->push(sp_fmt("column tolerance %.1fpt", tolerance));

	for (size_t row_index = 0; row_index < grouped->len; row_index++) {
		struct grouped_row *group = static_cast<struct grouped_row*>(grouped->items[row_index]);
		Map *cells = Map::create();	/* column index -> Vec * */
		Vec *all = Vec::create(), *row_cells = Vec::create();
		Strv *row_sources, *row_warnings = Strv::create(), *parts, *inherited;
		Strv *keys;
		Set *columns_seen = Set::create();
		StandardTableRow *row;
		Vec *groups;
		char *row_text;

		for (size_t j = 0; j < group->band->fragments->len; j++) {
			struct fragment *f = static_cast<struct fragment*>(group->band->fragments->items[j]);

			(static_cast<Vec*>(cells->setdefault(sp_int_str(f->column_index),
						      Vec::create())))->push(f);
		}

		for (size_t w = 0; w < group->wrapped->len; w++) {
			struct band *extra = static_cast<struct band*>(group->wrapped->items[w]);

			for (size_t j = 0; j < extra->fragments->len; j++) {
				struct fragment *f = static_cast<struct fragment*>(extra->fragments->items[j]);

				(static_cast<Vec*>(cells->setdefault(sp_int_str(f->column_index),
							      Vec::create())))->push(f);
			}
		}

		/*
		 * The canonical unit for a table row is the row, so a cell inherits
		 * the row's provenance when its own text is too short to match on
		 * its own.
		 */

		groups = Map::values(cells);
		for (size_t j = 0; j < groups->len; j++)
			all->extend(static_cast<const Vec*>(groups->items[j]));
		all->sort(by_y0_x0, NULL);
		parts = Strv::create();
		for (size_t j = 0; j < all->len; j++)
			parts->push(((struct fragment *)all->items[j])->text);
		row_text = normalize(sp_join(" ", parts));
		row_sources = sources_for(row_text, ctx->entries);

		keys = Map::keys(cells);
		{
			Vec *ordered = Vec::create();

			for (size_t j = 0; j < keys->len; j++)
				ordered->push((void *)keys->items[j]);
			ordered->sort(key_by_number, NULL);
			for (size_t j = 0; j < ordered->len; j++)
				keys->items[j] = static_cast<const char*>(ordered->items[j]);
		}

		for (size_t k = 0; k < keys->len; k++) {
			Vec *members = static_cast<Vec*>(cells->get(keys->items[k]));
			int64_t column_index = sp_to_int(keys->items[k]);
			StandardStructureStandardTableCell *cell;
			Strv *texts = Strv::create(), *direct;
			double cbox[4] = { INFINITY, INFINITY, -INFINITY, -INFINITY };
			const struct fragment *head;
			bool aligned, multi = false;
			int64_t span;
			char *text;

			members->sort(by_y0_x0, NULL);
			for (size_t j = 0; j < members->len; j++) {
				const struct fragment *m = static_cast<const struct fragment*>(members->items[j]);

				texts->push(m->text);
				cbox[0] = fmin(cbox[0], m->x0);
				cbox[1] = fmin(cbox[1], m->y0);
				cbox[2] = fmax(cbox[2], m->x1);
				cbox[3] = fmax(cbox[3], m->y1);
			}

			text = normalize(sp_join(" ", texts));
			span = span_of(members, centres, nc, tolerance, &aligned);
			cell = StandardStructureStandardTableCell::create();

			if (span > 1 && !aligned)
				cell->warnings->push("ambiguous_cell_span");

			head = static_cast<const struct fragment*>(members->items[0]);
			for (size_t j = 0; j < members->len; j++) {
				if (((struct fragment *)members->items[j])->y0 != head->y0)
					multi = true;
			}

			if (members->len > 1 && multi)
				cell->warnings->push("multi_line_cell");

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
					 !Re::match_p(PUNCTUATION_ONLY, 0, text);
			row_cells->push(cell);
			supporting->extend(direct);
		}

		for (size_t j = 0; j < row_cells->len; j++) {
			const StandardStructureStandardTableCell *cell =
				static_cast<const StandardStructureStandardTableCell*>(row_cells->items[j]);

			Set::add(columns_seen, sp_int_str(cell->column_index));
		}

		if (Set::len(columns_seen) != row_cells->len)
			row_warnings->push("overlapping_cells");

		inherited = row_sources->copy();
		for (size_t j = 0; j < row_cells->len; j++) {
			const StandardStructureStandardTableCell *cell =
				static_cast<const StandardStructureStandardTableCell*>(row_cells->items[j]);

			inherited->extend(cell->source_ids);
		}
		inherited = Strv::unique(inherited);

		if (inherited->len) {
			for (size_t j = 0; j < row_cells->len; j++) {
				StandardStructureStandardTableCell *cell =
					static_cast<StandardStructureStandardTableCell*>(row_cells->items[j]);

				if (cell->source_ids->len)
					continue;

				cell = copy_cell(cell);
				cell->source_ids = inherited;
				cell->provenance = PROVENANCE_QUALITY_ROW_INHERITED;
				row_cells->items[j] = cell;
			}
		} else {
			row_warnings->push("source_mapping_partial");
		}

		supporting->extend(inherited);
		row = StandardTableRow::create();
		row->row_index = (int64_t)row_index;
		row->page = ctx->page;
		row->bbox[0] = INFINITY;
		row->bbox[1] = group->band->y0;
		row->bbox[2] = -INFINITY;
		row->bbox[3] = group->band->y1;
		for (size_t j = 0; j < row_cells->len; j++) {
			const StandardStructureStandardTableCell *c =
				static_cast<const StandardStructureStandardTableCell*>(row_cells->items[j]);

			row->bbox[0] = fmin(row->bbox[0], c->bbox[0]);
			row->bbox[2] = fmax(row->bbox[2], c->bbox[2]);
			row->bbox[3] = fmax(row->bbox[3], c->bbox[3]);
		}
		row->cells = row_cells;
		row->evidence->push(sp_fmt("%zu cells", row_cells->len));
		row->warnings = row_warnings;
		rows->push(row);
	}

	if (rows->len < MIN_ROWS)
		return NULL;

	grid = Vec::create();
	for (size_t r = 0; r < rows->len; r++) {
		Strv *line = Strv::create();

		for (size_t c = 0; c < nc; c++)
			line->push("");
		grid->push(line);
	}

	for (size_t r = 0; r < rows->len; r++) {
		const StandardTableRow *row = static_cast<const StandardTableRow*>(rows->items[r]);

		for (size_t j = 0; j < row->cells->len; j++) {
			const StandardStructureStandardTableCell *cell =
				static_cast<const StandardStructureStandardTableCell*>(row->cells->items[j]);
			Strv *line = static_cast<Strv*>(grid->items[row->row_index]);

			if (0 <= cell->column_index && cell->column_index < (int64_t)nc)
				line->items[cell->column_index] = cell->text;
		}
	}

	header = looks_like_header(static_cast<const Strv*>(grid->items[0]), grid);
	first_row = SP_NEW(StandardTableRow);
	*first_row = *(StandardTableRow *)rows->items[0];
	first_row->header_candidate = header;
	first_row->evidence = first_row->evidence->copy();
	first_row->evidence->push("first row of the region");
	rows->items[0] = first_row;

	if (header != HEADER_CANDIDATE_TRUE)
		warnings->push("missing_header");

	if (bullet_led(grid))
		warnings->push("list_not_table");

	figure_caption = caption_for(region, ctx->bands, ctx->entries, page_height, "FIGURE");
	table_caption = caption_for(region, ctx->bands, ctx->entries, page_height, "TABLE");

	if (figure_caption->len && !table_caption->len)
		warnings->push("figure_region");

	for (size_t c = 0; c < nc; c++) {
		size_t filled = 0;

		for (size_t r = 0; r < grid->len; r++) {
			if (!sp_empty(((Strv *)grid->items[r])->items[c]))
				filled++;
		}

		if ((double)filled / (double)grid->len < 0.34) {
			warnings->push("unstable_columns");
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
			warnings->push("irregular_rows");
	}

	any = false;
	for (size_t r = 0; r < rows->len && !any; r++) {
		const StandardTableRow *row = static_cast<const StandardTableRow*>(rows->items[r]);

		for (size_t j = 0; j < row->cells->len; j++) {
			const StandardStructureStandardTableCell *cell =
				static_cast<const StandardStructureStandardTableCell*>(row->cells->items[j]);

			if (cell->warnings->contains("ambiguous_cell_span"))
				any = true;
		}
	}

	if (any)
		warnings->push("ambiguous_cell_span");

	any = false;
	for (size_t r = 0; r < rows->len; r++) {
		if ((((StandardTableRow *)rows->items[r])->warnings)->contains(
				     "overlapping_cells"))
			any = true;
	}

	if (any)
		warnings->push("overlapping_cells");

	any = false;
	for (size_t r = 0; r < rows->len; r++) {
		const StandardTableRow *row = static_cast<const StandardTableRow*>(rows->items[r]);

		for (size_t j = 0; j < row->cells->len; j++) {
			const StandardStructureStandardTableCell *cell =
				static_cast<const StandardStructureStandardTableCell*>(row->cells->items[j]);

			if (cell->semantic && !cell->source_ids->len)
				any = true;
		}
	}

	if (any)
		warnings->push("source_mapping_partial");

	box[0] = box[1] = INFINITY;
	box[2] = box[3] = -INFINITY;
	for (size_t r = 0; r < rows->len; r++) {
		const StandardTableRow *row = static_cast<const StandardTableRow*>(rows->items[r]);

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
		evidence->push("no caption, and too few rows to accept on shape alone");

	grid_val = spv_list();
	for (size_t r = 0; r < grid->len; r++)
		spv_append(grid_val, spv_from_strv(static_cast<const Strv*>(grid->items[r])));

	table = StandardTableCandidate::create();
	table->table_id = identifier(
		"tbl", spv_list_of(7, spv_str(ctx->standard_id), spv_str(ctx->revision),
				   spv_str(ctx->corpus_fingerprint),
				   spv_str(ctx->layout_fingerprint), spv_int(ctx->page),
				   rounded2(box), grid_val));
	region_sources = Strv::unique(supporting);

	if (0 < region_sources->len && region_sources->len <= MAX_REGION_SOURCES) {
		for (size_t r = 0; r < rows->len; r++) {
			StandardTableRow *row = SP_NEW(StandardTableRow);

			*row = *(StandardTableRow *)rows->items[r];
			row->cells = row->cells->copy();
			for (size_t j = 0; j < row->cells->len; j++) {
				StandardStructureStandardTableCell *cell =
					static_cast<StandardStructureStandardTableCell*>(row->cells->items[j]);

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
	table->warnings = Strv::unique(warnings);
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

static double *column_positions(const StandardTableCandidate *table, size_t *n)
{
	Map *columns = Map::create();	/* column index -> left edges (double *) */
	Strv *keys;
	Vec *ordered = Vec::create();
	double *out;

	for (size_t r = 0; r < table->rows->len; r++) {
		const StandardTableRow *row = static_cast<const StandardTableRow*>(table->rows->items[r]);

		for (size_t j = 0; j < row->cells->len; j++) {
			const StandardStructureStandardTableCell *cell =
				static_cast<const StandardStructureStandardTableCell*>(row->cells->items[j]);

			(static_cast<Vec*>(columns->setdefault(sp_int_str(cell->column_index),
						      Vec::create())))->push((void *)&cell->bbox[0]);
		}
	}

	keys = Map::keys(columns);
	for (size_t i = 0; i < keys->len; i++)
		ordered->push((void *)keys->items[i]);
	ordered->sort(key_by_number, NULL);

	*n = ordered->len;
	out = SP_NEW_N(double, ordered->len ? ordered->len : 1);
	for (size_t i = 0; i < ordered->len; i++) {
		Vec *edges = static_cast<Vec*>(columns->get(static_cast<const char*>(ordered->items[i])));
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
 * @param tables    Tables found (StandardTableCandidate *).
 * @param artifact  Layout artifact.
 * @return The continuation links (StandardTableContinuation *); NULL
 *         with a pending error.
 * @exception StandardStructureError when a table's page is not in the artifact.
 */

static Vec *continuations_of(const Vec *tables, const sp_val *artifact)
{
	Map *by_page = Map::create();
	Vec *found = Vec::create();

	for (size_t i = 0; i < tables->len; i++) {
		StandardTableCandidate *table = static_cast<StandardTableCandidate*>(tables->items[i]);

		(static_cast<Vec*>(by_page->setdefault(sp_int_str(table->page_start), Vec::create())))->push(
			    table);
	}

	for (size_t i = 0; i < tables->len; i++) {
		const StandardTableCandidate *table = static_cast<const StandardTableCandidate*>(tables->items[i]);
		Vec *next;
		sp_val *size = page_size(artifact, table->page_start);

		if (!size)
			return NULL;

		if (table->bbox[3] < spv_as_float(spv_at(size, 3), 0.0) * PAGE_BOTTOM_SHARE)
			continue;

		next = static_cast<Vec*>(by_page->get(sp_int_str(table->page_end + 1)));
		for (size_t j = 0; next && j < next->len; j++) {
			const StandardTableCandidate *other = static_cast<const StandardTableCandidate*>(next->items[j]);
			StandardTableContinuation *link;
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

			link = StandardTableContinuation::create();
			link->from_table_id = table->table_id;
			link->to_table_id = other->table_id;
			link->evidence->push("table reaches the bottom of its page");
			link->evidence->push(
				     "next table begins at the top of the following page");
			link->evidence->push(
				     sp_fmt("%zu column positions agree within %.1fpt", nd, worst));

			{
				const StandardTableRow *a = static_cast<const StandardTableRow*>(table->rows->items[0]);
				const StandardTableRow *b = static_cast<const StandardTableRow*>(other->rows->items[0]);

				repeated = a->cells->len == b->cells->len;
				for (size_t k = 0; repeated && k < a->cells->len; k++) {
					const StandardStructureStandardTableCell *x =
						static_cast<const StandardStructureStandardTableCell*>(a->cells->items[k]);
					const StandardStructureStandardTableCell *y =
						static_cast<const StandardStructureStandardTableCell*>(b->cells->items[k]);

					repeated = sp_streq(x->text, y->text);
				}
			}

			if (repeated)
				link->evidence->push(
					     "header row repeated on the continuation");
			else
				link->warnings->push("continuation_uncertain");

			found->push(link);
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

static StandardBitfieldCandidate *bitfield_for(
	const StandardTableCandidate *table)
{
	for (size_t r = 0; r < table->rows->len; r++) {
		const StandardTableRow *row = static_cast<const StandardTableRow*>(table->rows->items[r]);
		Strv *values = Strv::create();
		const double **boxes = SP_NEW_N(const double *, table->column_count + 1);
		Vec *bit_labels = Vec::create(), *spans = Vec::create();
		StandardBitfieldCandidate *candidate;
		const StandardBitLabel *first, *last;
		int64_t start, end;

		for (int64_t c = 0; c < table->column_count; c++)
			values->push("");

		for (size_t j = 0; j < row->cells->len; j++) {
			const StandardStructureStandardTableCell *cell =
				static_cast<const StandardStructureStandardTableCell*>(row->cells->items[j]);

			if (0 <= cell->column_index && cell->column_index < table->column_count) {
				values->items[cell->column_index] = cell->text;
				boxes[cell->column_index] = cell->bbox;
			}
		}

		if (!bit_label_run(values, &start, &end))
			continue;

		for (int64_t index = start; index < end; index++) {
			StandardBitLabel *label;

			if (!is_integer(values->items[index]) || !boxes[index])
				continue;

			label = StandardBitLabel::create();
			label->value = int_of(values->items[index]);
			label->column_index = index;
			memcpy(label->bbox, boxes[index], sizeof(label->bbox));
			bit_labels->push(label);
		}

		if (bit_labels->len < MIN_BIT_LABELS)
			continue;

		for (size_t o = 0; o < table->rows->len; o++) {
			const StandardTableRow *other = static_cast<const StandardTableRow*>(table->rows->items[o]);

			if (other->row_index == row->row_index)
				continue;

			for (size_t j = 0; j < other->cells->len; j++) {
				const StandardStructureStandardTableCell *cell =
					static_cast<const StandardStructureStandardTableCell*>(other->cells->items[j]);
				sp_val *covered = spv_list();
				StandardBitfieldSpan *span;

				for (size_t k = 0; k < bit_labels->len; k++) {
					const StandardBitLabel *label =
						static_cast<const StandardBitLabel*>(bit_labels->items[k]);
					double middle = (label->bbox[0] + label->bbox[2]) / 2;

					if (cell->bbox[0] <= middle && middle <= cell->bbox[2])
						spv_append(covered, spv_int(label->value));
				}

				if (spv_len(covered) < 2)
					continue;

				span = StandardBitfieldSpan::create();
				span->text = cell->text;
				span->row_index = cell->row_index;
				memcpy(span->bbox, cell->bbox, sizeof(span->bbox));
				span->covered_labels = covered;
				span->source_ids = cell->source_ids;
				span->warnings = cell->warnings;
				spans->push(span);
			}
		}

		first = static_cast<const StandardBitLabel*>(bit_labels->items[0]);
		last = static_cast<const StandardBitLabel*>(bit_labels->items[bit_labels->len - 1]);
		candidate = StandardBitfieldCandidate::create();
		candidate->bitfield_id = identifier(
			"bit", spv_list_of(2, spv_str(table->table_id), spv_int(row->row_index)));
		candidate->table_id = table->table_id;
		candidate->page = table->page_start;
		candidate->label_row_index = row->row_index;
		candidate->bit_labels = bit_labels;
		candidate->spans = spans;
		candidate->evidence->push(
			     sp_fmt("%zu consecutive integer labels", bit_labels->len));
		candidate->evidence->push(first->value > last->value ? "descending"
									     : "ascending");
		candidate->evidence->push(
			     sp_fmt("%zu cells span more than one label", spans->len));
		if (!spans->len)
			candidate->warnings->push("no cell spans a label range");

		return candidate;
	}

	return NULL;
}

/**
 * @brief Proposes table and bitfield geometry for one revision. Reads only.
 *
 * @param units               Canonical units of the revision
 *                            (StandardDocumentUnit *).
 * @param artifact            Layout artifact of the same revision, a dict.
 * @param standard_id         Standard the units belong to.
 * @param revision            Revision of that standard.
 * @param corpus_fingerprint  Fingerprint of the corpus the units come from.
 * @return The proposed structures; NULL with a pending error on failure.
 * @exception StandardStructureError when the artifact has no pages or no
 *            fingerprint.
 * @exception KeyError when a page, block or line of the artifact lacks a key.
 */

StandardStructureSet *standard_structure_extract_structures(
	const Vec *units, const sp_val *artifact, const char *standard_id,
	const char *revision, const char *corpus_fingerprint)
{
	StandardStructureSet *result = StandardStructureSet::create();
	Map *sources, *onward;
	Vec *tables = Vec::create(), *continuations;
	sp_val *layout_fingerprint, *page;

	if (!spv_is_dict(artifact) || !spv_truthy(spv_get(artifact, "pages")))
		return static_cast<StandardStructureSet*>(sp_raise(&StandardStructureError, "layout artifact has no pages"));

	layout_fingerprint = spv_get(artifact, "layout_fingerprint");
	if (!spv_is_str(layout_fingerprint))
		return static_cast<StandardStructureSet*>(sp_raise(&StandardStructureError, "layout artifact has no fingerprint"));

	sources = page_sources(units);

	SPV_LIST_FOREACH(spv_get(artifact, "pages"), page) {
		Vec *fragments, *bands, *regions, *entries;
		Set *excluded;
		struct build_context ctx;
		sp_val *number, *size;

		fragments = page_fragments(page);
		if (!fragments)
			return NULL;

		bands = bands_of(fragments);
		number = require(page, "page");
		if (!number && sp_err())
			return NULL;

		entries = static_cast<Vec*>(sources->get(sp_int_str(spv_as_int(number, 0))));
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
			StandardTableCandidate *table =
				build_table(static_cast<const Vec*>(regions->items[i]), &ctx);

			if (table)
				tables->push(table);
		}
	}

	continuations = continuations_of(tables, artifact);
	if (!continuations)
		return NULL;

	onward = Map::create();
	for (size_t i = 0; i < continuations->len; i++) {
		const StandardTableContinuation *link = static_cast<const StandardTableContinuation*>(continuations->items[i]);

		(static_cast<Strv*>(onward->setdefault(link->from_table_id, Strv::create())))->push(
			     link->to_table_id);
	}

	for (size_t i = 0; i < tables->len; i++) {
		StandardTableCandidate *table = SP_NEW(StandardTableCandidate);
		Strv *ids;

		*table = *(StandardTableCandidate *)tables->items[i];
		ids = static_cast<Strv*>(onward->get(table->table_id));
		table->continuation_ids = ids ? ids->copy() : Strv::create();
		result->tables->push(table);
	}

	for (size_t i = 0; i < result->tables->len; i++) {
		StandardBitfieldCandidate *item = bitfield_for(static_cast<const StandardTableCandidate*>(result->tables->items[i]));

		if (item)
			result->bitfields->push(item);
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

static bool all_known(const Strv *ids, const Set *known)
{
	for (size_t i = 0; ids && i < ids->len; i++) {
		if (!Set::has(known, ids->items[i]))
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

int standard_structure_validate_structures(const StandardStructureSet *structures,
					   const sp_val *artifact,
					   const Set *source_ids)
{
	Map *pages = Map::create();	/* page number -> size sp_val */
	Set *known = Set::create();
	sp_val *entry;

	SPV_LIST_FOREACH(spv_get(artifact, "pages"), entry) {
		sp_val *number = require(entry, "page"), *size;

		if (!number && sp_err())
			return -1;

		size = require(entry, "size");
		if (!size && sp_err())
			return -1;

		pages->set(sp_int_str(spv_as_int(number, 0)), size);
	}

	for (size_t i = 0; i < structures->tables->len; i++) {
		const StandardTableCandidate *table = static_cast<const StandardTableCandidate*>(structures->tables->items[i]);

		Set::add(known, table->table_id);
	}

	for (size_t i = 0; i < structures->tables->len; i++) {
		const StandardTableCandidate *table = static_cast<const StandardTableCandidate*>(structures->tables->items[i]);
		sp_val *size;
		double width, height;
		int64_t *indexes;

		if (!pages->has(sp_int_str(table->page_start)) ||
		    !pages->has(sp_int_str(table->page_end)))
			return SP_RAISE_INT(&StandardStructureError,
					    "table references a page that does not exist");

		size = static_cast<sp_val*>(pages->get(sp_int_str(table->page_start)));
		width = spv_as_float(spv_at(size, 2), 0.0);
		height = spv_as_float(spv_at(size, 3), 0.0);

		if (check_box(table->bbox, width, height) < 0)
			return -1;

		for (size_t r = 0; r < table->rows->len; r++) {
			const StandardTableRow *row = static_cast<const StandardTableRow*>(table->rows->items[r]);

			if (check_box(row->bbox, width, height) < 0)
				return -1;
		}

		for (size_t r = 0; r < table->rows->len; r++) {
			const StandardTableRow *row = static_cast<const StandardTableRow*>(table->rows->items[r]);

			for (size_t j = 0; j < row->cells->len; j++) {
				const StandardStructureStandardTableCell *cell =
					static_cast<const StandardStructureStandardTableCell*>(row->cells->items[j]);

				if (check_box(cell->bbox, width, height) < 0)
					return -1;
			}
		}

		indexes = SP_NEW_N(int64_t, table->rows->len + 1);
		for (size_t r = 0; r < table->rows->len; r++) {
			const StandardTableRow *row = static_cast<const StandardTableRow*>(table->rows->items[r]);

			indexes[r] = row->row_index;
		}

		if (!is_sorted(indexes, table->rows->len))
			return SP_RAISE_INT(&StandardStructureError, "rows are not in order");

		for (size_t r = 0; r < table->rows->len; r++) {
			const StandardTableRow *row = static_cast<const StandardTableRow*>(table->rows->items[r]);
			int64_t *columns = SP_NEW_N(int64_t, row->cells->len + 1);

			for (size_t j = 0; j < row->cells->len; j++)
				columns[j] = ((StandardStructureStandardTableCell *)
						      row->cells->items[j])->column_index;

			if (!is_sorted(columns, row->cells->len))
				return SP_RAISE_INT(&StandardStructureError,
						    "columns are not in order");

			for (size_t j = 0; j < row->cells->len; j++) {
				const StandardStructureStandardTableCell *cell =
					static_cast<const StandardStructureStandardTableCell*>(row->cells->items[j]);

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
		const StandardTableContinuation *link =
			static_cast<const StandardTableContinuation*>(structures->continuations->items[i]);

		if (!Set::has(known, link->from_table_id) ||
		    !Set::has(known, link->to_table_id))
			return SP_RAISE_INT(&StandardStructureError,
					    "continuation names an unknown table");
	}

	for (size_t i = 0; i < structures->bitfields->len; i++) {
		const StandardBitfieldCandidate *bitfield =
			static_cast<const StandardBitfieldCandidate*>(structures->bitfields->items[i]);
		int64_t step = 0;

		if (!Set::has(known, bitfield->table_id))
			return SP_RAISE_INT(&StandardStructureError,
					    "bitfield names an unknown table");

		for (size_t k = 0; k + 1 < bitfield->bit_labels->len; k++) {
			const StandardBitLabel *a = static_cast<const StandardBitLabel*>(bitfield->bit_labels->items[k]);
			const StandardBitLabel *b = static_cast<const StandardBitLabel*>(bitfield->bit_labels->items[k + 1]);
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
 *         (StandardStructureStandardTableCell *).
 */

Vec *standard_structure_unresolved_semantic_cells(
	const StandardTableCandidate *table)
{
	Vec *cells = Vec::create();

	for (size_t r = 0; r < table->rows->len; r++) {
		const StandardTableRow *row = static_cast<const StandardTableRow*>(table->rows->items[r]);

		for (size_t j = 0; j < row->cells->len; j++) {
			StandardStructureStandardTableCell *cell = static_cast<StandardStructureStandardTableCell*>(row->cells->items[j]);

			if (cell->semantic && !cell->source_ids->len)
				cells->push(cell);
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

const char *standard_structure_promotion_state(const StandardTableCandidate *table)
{
	return standard_structure_unresolved_semantic_cells(table)->len
		       ? "BLOCKED_UNRESOLVED_PROVENANCE"
		       : "PROVENANCE_SUFFICIENT";
}

/**
 * @brief Counts the cells of some tables by provenance quality.
 *
 * @param tables  Tables to count (StandardTableCandidate *).
 * @return A dict of int: one key per quality met, "UNRESOLVED_SEMANTIC" when
 *         a semantic cell has no source, and "TOTAL" last.
 */

sp_val *standard_structure_provenance_counts(const Vec *tables)
{
	sp_val *counts = spv_dict();
	int64_t total = 0;

	for (size_t t = 0; t < tables->len; t++) {
		const StandardTableCandidate *table = static_cast<const StandardTableCandidate*>(tables->items[t]);

		for (size_t r = 0; r < table->rows->len; r++) {
			const StandardTableRow *row = static_cast<const StandardTableRow*>(table->rows->items[r]);

			for (size_t j = 0; j < row->cells->len; j++) {
				const StandardStructureStandardTableCell *cell =
					static_cast<const StandardStructureStandardTableCell*>(row->cells->items[j]);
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

char *standard_structure_structure_fingerprint(const StandardStructureSet *structures)
{
	return standard_schema_sha256_json(spv_dict_of(
		"structure_schema_version", spv_int(STANDARD_STRUCTURE_STRUCTURE_SCHEMA_VERSION),
		"structure_extractor_version",
		spv_str(STANDARD_STRUCTURE_STRUCTURE_EXTRACTOR_VERSION),
		"structures", structures->to_val(), NULL));
}
