/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Deterministic table and bitfield geometry derived from a standard's layout.
 *
 * Reads the word boxes already extracted for a revision and proposes table
 * regions, rows, columns and cells. It proposes only: nothing here asserts
 * what a table means. A run of visible bit labels is recorded as visible
 * labels with their boxes, never as a msb/lsb/width/mask, and every candidate
 * keeps the canonical source ids it came from so a citation still comes from
 * the corpus. The canonical text corpus is read for provenance only, and is
 * never written.
 */

#ifndef STANDARD_STANDARD_STRUCTURE_H
#define STANDARD_STANDARD_STRUCTURE_H

#include <common/sp.h>

#define STANDARD_STRUCTURE_STRUCTURE_SCHEMA_VERSION 2
#define STANDARD_STRUCTURE_STRUCTURE_EXTRACTOR_VERSION "geometry-tables-v2"

/** Raised on a layout or a structure set that cannot be used. Derives from RuntimeError. */

SP_EXC_DECLARE(StandardStructureError);

/** Whether a table's geometry was accepted without an operator. */

enum geometry_status {
	GEOMETRY_STATUS_AUTO_GEOMETRY_OK,
	GEOMETRY_STATUS_NEEDS_REVIEW,
	GEOMETRY_STATUS_REJECTED_GEOMETRY,
};

/**
 * @brief Gives the stored name of a geometry status.
 *
 * @param value  Geometry status.
 * @return Its name, e.g. "NEEDS_REVIEW".
 */

const char *geometry_status_str(enum geometry_status value);

/**
 * @brief Reads a geometry status from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the geometry status.
 * @return false when the name is not a geometry status.
 */

bool geometry_status_parse(const char *text, enum geometry_status *out);

/** Why a cell carries the canonical sources it does. */

enum provenance_quality {
	PROVENANCE_QUALITY_DIRECT_TEXT_MATCH,
	PROVENANCE_QUALITY_ROW_INHERITED,
	PROVENANCE_QUALITY_TABLE_REGION_INHERITED,
	PROVENANCE_QUALITY_UNRESOLVED,
};

/**
 * @brief Gives the stored name of a provenance quality.
 *
 * @param value  Provenance quality.
 * @return Its name, e.g. "ROW_INHERITED".
 */

const char *provenance_quality_str(enum provenance_quality value);

/**
 * @brief Reads a provenance quality from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the provenance quality.
 * @return false when the name is not a provenance quality.
 */

bool provenance_quality_parse(const char *text, enum provenance_quality *out);

/** Whether a row reads as the header of its table. */

enum header_candidate {
	HEADER_CANDIDATE_TRUE,
	HEADER_CANDIDATE_FALSE,
	HEADER_CANDIDATE_UNKNOWN,
};

/**
 * @brief Gives the stored name of a header verdict.
 *
 * @param value  Header verdict.
 * @return Its name, e.g. "UNKNOWN".
 */

const char *header_candidate_str(enum header_candidate value);

/**
 * @brief Reads a header verdict from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the header verdict.
 * @return false when the name is not a header verdict.
 */

bool header_candidate_parse(const char *text, enum header_candidate *out);

/** One proposed cell of a table candidate. */

struct standard_structure_standard_table_cell {
	const char *cell_id;
	int64_t row_index;
	int64_t column_index;
	int64_t page;
	double bbox[4];
	const char *text;
	struct sp_strv *source_ids;	/**< defaults to empty */
	int64_t colspan_candidate;	/**< defaults to 1 */
	int64_t rowspan_candidate;	/**< defaults to 1 */
	struct sp_strv *warnings;	/**< defaults to empty */
	enum provenance_quality provenance;	/**< defaults to UNRESOLVED */
	bool semantic;	/**< defaults to true; false for blank or punctuation-only text */
};

/**
 * @brief Allocates a cell holding the defaults.
 *
 * @return The cell; its required fields are zero until the caller sets them.
 */

struct standard_structure_standard_table_cell *standard_structure_standard_table_cell_new(
	void);

/**
 * @brief Serializes a cell, fields in declaration order.
 *
 * @param self  Cell to serialize.
 * @return A dict with one key per field.
 */

sp_val *standard_structure_standard_table_cell_to_val(
	const struct standard_structure_standard_table_cell *self);

/** One proposed row of a table candidate. */

struct standard_table_row {
	int64_t row_index;
	int64_t page;
	double bbox[4];
	struct sp_vec *cells;	/**< struct standard_structure_standard_table_cell * */
	enum header_candidate header_candidate;	/**< defaults to UNKNOWN */
	struct sp_strv *evidence;	/**< defaults to empty */
	struct sp_strv *warnings;	/**< defaults to empty */
};

/**
 * @brief Allocates a row holding the defaults.
 *
 * @return The row; its required fields are zero and cells is empty.
 */

struct standard_table_row *standard_table_row_new(void);

/**
 * @brief Serializes a row and its cells.
 *
 * @param self  Row to serialize.
 * @return A dict: row_index, page, bbox, cells, header_candidate, evidence,
 *         warnings.
 */

sp_val *standard_table_row_to_val(const struct standard_table_row *self);

/** One visible bit label of a ruler row, with the box it was printed in. */

struct standard_bit_label {
	int64_t value;
	int64_t column_index;
	double bbox[4];
};

/**
 * @brief Allocates a zeroed bit label.
 *
 * @return The label.
 */

struct standard_bit_label *standard_bit_label_new(void);

/**
 * @brief Serializes a bit label.
 *
 * @param self  Label to serialize.
 * @return A dict: value, column_index, bbox.
 */

sp_val *standard_bit_label_to_val(const struct standard_bit_label *self);

/** A cell that reaches across several bit labels. */

struct standard_bitfield_span {
	const char *text;
	int64_t row_index;
	double bbox[4];
	sp_val *covered_labels;		/**< list of int */
	struct sp_strv *source_ids;	/**< defaults to empty */
	struct sp_strv *warnings;	/**< defaults to empty */
};

/**
 * @brief Allocates a span holding the defaults.
 *
 * @return The span; text is NULL and covered_labels an empty list.
 */

struct standard_bitfield_span *standard_bitfield_span_new(void);

/**
 * @brief Serializes a span.
 *
 * @param self  Span to serialize.
 * @return A dict: text, row_index, bbox, covered_labels, source_ids, warnings.
 */

sp_val *standard_bitfield_span_to_val(const struct standard_bitfield_span *self);

/** Geometry that resembles a bit-position layout. Not a packet definition. */

struct standard_bitfield_candidate {
	const char *bitfield_id;
	const char *table_id;
	int64_t page;
	int64_t label_row_index;
	struct sp_vec *bit_labels;	/**< struct standard_bit_label * */
	struct sp_vec *spans;		/**< struct standard_bitfield_span * */
	struct sp_strv *evidence;	/**< defaults to empty */
	struct sp_strv *warnings;	/**< defaults to empty */
	const char *review_status;	/**< defaults to "UNREVIEWED" */
};

/**
 * @brief Allocates a bitfield candidate holding the defaults.
 *
 * @return The candidate; its identities are NULL and its lists empty.
 */

struct standard_bitfield_candidate *standard_bitfield_candidate_new(void);

/**
 * @brief Serializes a bitfield candidate with its labels and spans.
 *
 * @param self  Candidate to serialize.
 * @return A dict with one key per field, in declaration order.
 */

sp_val *standard_bitfield_candidate_to_val(const struct standard_bitfield_candidate *self);

/** A proposed link from a table to the one that continues it on the next page. */

struct standard_table_continuation {
	const char *from_table_id;
	const char *to_table_id;
	struct sp_strv *evidence;	/**< defaults to empty */
	struct sp_strv *warnings;	/**< defaults to empty */
};

/**
 * @brief Allocates a continuation holding the defaults.
 *
 * @return The continuation; its table identities are NULL.
 */

struct standard_table_continuation *standard_table_continuation_new(void);

/**
 * @brief Serializes a continuation.
 *
 * @param self  Continuation to serialize.
 * @return A dict: from_table_id, to_table_id, evidence, warnings.
 */

sp_val *standard_table_continuation_to_val(const struct standard_table_continuation *self);

/** One proposed table: its rows, where it sits and what it was derived from. */

struct standard_table_candidate {
	int64_t schema_version;
	const char *table_id;
	const char *standard_id;
	const char *revision;
	const char *corpus_fingerprint;
	const char *layout_fingerprint;
	const char *structure_extractor_version;
	int64_t page_start;
	int64_t page_end;
	double bbox[4];
	int64_t row_count;
	int64_t column_count;
	struct sp_vec *rows;			/**< struct standard_table_row * */
	struct sp_strv *caption_source_ids;	/**< defaults to empty */
	struct sp_strv *supporting_source_ids;	/**< defaults to empty */
	struct sp_strv *continuation_ids;	/**< defaults to empty */
	struct sp_strv *evidence;		/**< defaults to empty */
	struct sp_strv *warnings;		/**< defaults to empty */
	enum geometry_status geometry_status;	/**< defaults to NEEDS_REVIEW */
	const char *review_status;		/**< defaults to "UNREVIEWED" */
};

/**
 * @brief Allocates a table candidate holding the defaults.
 *
 * @return The candidate; its required fields are zero and its lists empty.
 */

struct standard_table_candidate *standard_table_candidate_new(void);

/**
 * @brief Serializes a table candidate with its rows and cells.
 *
 * @param self  Candidate to serialize.
 * @return A dict with one key per field, in declaration order.
 */

sp_val *standard_table_candidate_to_val(const struct standard_table_candidate *self);

/**
 * @brief Lays the table out as text, for an operator to read at a glance.
 *
 * @param self  Table to lay out.
 * @return One struct sp_strv * per row, column_count texts each; a column no
 *         cell of the row occupies holds "".
 */

struct sp_vec *standard_table_candidate_grid(const struct standard_table_candidate *self);

/** Everything the geometry pass proposes for one revision. */

struct standard_structure_set {
	struct sp_vec *tables;		/**< struct standard_table_candidate * */
	struct sp_vec *bitfields;	/**< struct standard_bitfield_candidate * */
	struct sp_vec *continuations;	/**< struct standard_table_continuation * */
};

/**
 * @brief Allocates an empty structure set.
 *
 * @return The set, with three empty lists.
 */

struct standard_structure_set *standard_structure_set_new(void);

/**
 * @brief Serializes a structure set.
 *
 * @param self  Set to serialize.
 * @return A dict: tables, bitfields, continuations.
 */

sp_val *standard_structure_set_to_val(const struct standard_structure_set *self);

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
	const char *revision, const char *corpus_fingerprint);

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
					   const struct sp_set *source_ids);

/**
 * @brief Lists the text-bearing cells that carry no canonical source at all.
 *
 * @param table  Table to inspect.
 * @return The cells, in row then column order
 *         (struct standard_structure_standard_table_cell *).
 */

struct sp_vec *standard_structure_unresolved_semantic_cells(
	const struct standard_table_candidate *table);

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

const char *standard_structure_promotion_state(const struct standard_table_candidate *table);

/**
 * @brief Counts the cells of some tables by provenance quality.
 *
 * @param tables  Tables to count (struct standard_table_candidate *).
 * @return A dict of int: one key per quality met, "UNRESOLVED_SEMANTIC" when
 *         a semantic cell has no source, and "TOTAL" last.
 */

sp_val *standard_structure_provenance_counts(const struct sp_vec *tables);

/**
 * @brief Fingerprints a structure set together with the extractor that made it.
 *
 * @param structures  Structures to fingerprint.
 * @return 64 lowercase hex digits; NULL with a pending error on failure.
 * @exception ValueError when a box holds a NaN or an infinity.
 */

char *standard_structure_structure_fingerprint(const struct standard_structure_set *structures);

#endif
