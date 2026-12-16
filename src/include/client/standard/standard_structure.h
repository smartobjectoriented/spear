/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

class StandardBitLabel;
class StandardBitfieldCandidate;
class StandardBitfieldSpan;
class StandardStructureSet;
class StandardStructureStandardTableCell;
class StandardTableCandidate;
class StandardTableContinuation;
class StandardTableRow;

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

class StandardStructureStandardTableCell {
public:
	const char *cell_id;
	int64_t row_index;
	int64_t column_index;
	int64_t page;
	double bbox[4];
	const char *text;
	Strv *source_ids;	/**< defaults to empty */
	int64_t colspan_candidate;	/**< defaults to 1 */
	int64_t rowspan_candidate;	/**< defaults to 1 */
	Strv *warnings;	/**< defaults to empty */
	enum provenance_quality provenance;	/**< defaults to UNRESOLVED */
	bool semantic;	/**< defaults to true; false for blank or punctuation-only text */

	/**
	 * @brief Allocates a cell holding the defaults.
	 *
	 * @return The cell; its required fields are zero until the caller sets them.
	 */

	static StandardStructureStandardTableCell *create();

	/**
	 * @brief Serializes a cell, fields in declaration order.
	 *
	 * @return A dict with one key per field.
	 */

	sp_val *to_val() const;
};

/** One proposed row of a table candidate. */

class StandardTableRow {
public:
	int64_t row_index;
	int64_t page;
	double bbox[4];
	Vec *cells;	/**< StandardStructureStandardTableCell * */
	enum header_candidate header_candidate;	/**< defaults to UNKNOWN */
	Strv *evidence;	/**< defaults to empty */
	Strv *warnings;	/**< defaults to empty */

	/**
	 * @brief Allocates a row holding the defaults.
	 *
	 * @return The row; its required fields are zero and cells is empty.
	 */

	static StandardTableRow *create();

	/**
	 * @brief Serializes a row and its cells.
	 *
	 * @return A dict: row_index, page, bbox, cells, header_candidate, evidence,
	 *         warnings.
	 */

	sp_val *to_val() const;
};

/** One visible bit label of a ruler row, with the box it was printed in. */

class StandardBitLabel {
public:
	int64_t value;
	int64_t column_index;
	double bbox[4];

	/**
	 * @brief Allocates a zeroed bit label.
	 *
	 * @return The label.
	 */

	static StandardBitLabel *create();

	/**
	 * @brief Serializes a bit label.
	 *
	 * @return A dict: value, column_index, bbox.
	 */

	sp_val *to_val() const;
};

/** A cell that reaches across several bit labels. */

class StandardBitfieldSpan {
public:
	const char *text;
	int64_t row_index;
	double bbox[4];
	sp_val *covered_labels;		/**< list of int */
	Strv *source_ids;	/**< defaults to empty */
	Strv *warnings;	/**< defaults to empty */

	/**
	 * @brief Allocates a span holding the defaults.
	 *
	 * @return The span; text is NULL and covered_labels an empty list.
	 */

	static StandardBitfieldSpan *create();

	/**
	 * @brief Serializes a span.
	 *
	 * @return A dict: text, row_index, bbox, covered_labels, source_ids, warnings.
	 */

	sp_val *to_val() const;
};

/** Geometry that resembles a bit-position layout. Not a packet definition. */

class StandardBitfieldCandidate {
public:
	const char *bitfield_id;
	const char *table_id;
	int64_t page;
	int64_t label_row_index;
	Vec *bit_labels;	/**< StandardBitLabel * */
	Vec *spans;		/**< StandardBitfieldSpan * */
	Strv *evidence;	/**< defaults to empty */
	Strv *warnings;	/**< defaults to empty */
	const char *review_status;	/**< defaults to "UNREVIEWED" */

	/**
	 * @brief Allocates a bitfield candidate holding the defaults.
	 *
	 * @return The candidate; its identities are NULL and its lists empty.
	 */

	static StandardBitfieldCandidate *create();

	/**
	 * @brief Serializes a bitfield candidate with its labels and spans.
	 *
	 * @return A dict with one key per field, in declaration order.
	 */

	sp_val *to_val() const;
};

/** A proposed link from a table to the one that continues it on the next page. */

class StandardTableContinuation {
public:
	const char *from_table_id;
	const char *to_table_id;
	Strv *evidence;	/**< defaults to empty */
	Strv *warnings;	/**< defaults to empty */

	/**
	 * @brief Allocates a continuation holding the defaults.
	 *
	 * @return The continuation; its table identities are NULL.
	 */

	static StandardTableContinuation *create();

	/**
	 * @brief Serializes a continuation.
	 *
	 * @return A dict: from_table_id, to_table_id, evidence, warnings.
	 */

	sp_val *to_val() const;
};

/** One proposed table: its rows, where it sits and what it was derived from. */

class StandardTableCandidate {
public:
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
	Vec *rows;			/**< StandardTableRow * */
	Strv *caption_source_ids;	/**< defaults to empty */
	Strv *supporting_source_ids;	/**< defaults to empty */
	Strv *continuation_ids;	/**< defaults to empty */
	Strv *evidence;		/**< defaults to empty */
	Strv *warnings;		/**< defaults to empty */
	enum geometry_status geometry_status;	/**< defaults to NEEDS_REVIEW */
	const char *review_status;		/**< defaults to "UNREVIEWED" */

	/**
	 * @brief Allocates a table candidate holding the defaults.
	 *
	 * @return The candidate; its required fields are zero and its lists empty.
	 */

	static StandardTableCandidate *create();

	/**
	 * @brief Serializes a table candidate with its rows and cells.
	 *
	 * @return A dict with one key per field, in declaration order.
	 */

	sp_val *to_val() const;

	/**
	 * @brief Lays the table out as text, for an operator to read at a glance.
	 *
	 * @return One Strv * per row, column_count texts each; a column no
	 *         cell of the row occupies holds "".
	 */

	Vec *grid() const;
};

/** Everything the geometry pass proposes for one revision. */

class StandardStructureSet {
public:
	Vec *tables;		/**< StandardTableCandidate * */
	Vec *bitfields;	/**< StandardBitfieldCandidate * */
	Vec *continuations;	/**< StandardTableContinuation * */

	/**
	 * @brief Allocates an empty structure set.
	 *
	 * @return The set, with three empty lists.
	 */

	static StandardStructureSet *create();

	/**
	 * @brief Serializes a structure set.
	 *
	 * @return A dict: tables, bitfields, continuations.
	 */

	sp_val *to_val() const;
};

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

int standard_structure_validate_structures(const StandardStructureSet *structures,
					   const sp_val *artifact,
					   const Set *source_ids);

/**
 * @brief Lists the text-bearing cells that carry no canonical source at all.
 *
 * @param table  Table to inspect.
 * @return The cells, in row then column order
 *         (StandardStructureStandardTableCell *).
 */

Vec *standard_structure_unresolved_semantic_cells(
	const StandardTableCandidate *table);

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

const char *standard_structure_promotion_state(const StandardTableCandidate *table);

/**
 * @brief Counts the cells of some tables by provenance quality.
 *
 * @param tables  Tables to count (StandardTableCandidate *).
 * @return A dict of int: one key per quality met, "UNRESOLVED_SEMANTIC" when
 *         a semantic cell has no source, and "TOTAL" last.
 */

sp_val *standard_structure_provenance_counts(const Vec *tables);

/**
 * @brief Fingerprints a structure set together with the extractor that made it.
 *
 * @param structures  Structures to fingerprint.
 * @return 64 lowercase hex digits; NULL with a pending error on failure.
 * @exception ValueError when a box holds a NaN or an infinity.
 */

char *standard_structure_structure_fingerprint(const StandardStructureSet *structures);

#endif
