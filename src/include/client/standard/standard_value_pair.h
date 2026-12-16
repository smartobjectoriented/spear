/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * A 64-bit value written across two words, and when that may be believed.
 *
 * A bit range is local to its word, for almost every label. Some labels state
 * bits in another coordinate system: a 64-bit quantity split over two 32-bit
 * words prints its high half as 63..32 and its low half as 31..0. The 63..32
 * is a position inside the value, not in any word.
 *
 * This module pairs a 63..32 segment with a 31..0 segment only when the
 * document itself says they are halves of one value: the same name once the
 * range is removed, the same units, explicit word numbers, adjacent words,
 * high before low, and the two halves covering 63..0 exactly once. Nothing is
 * measured and no prose is read. When any part is unclear the pair is
 * refused, with the reason.
 *
 * Deliberately narrow: repeated word-local ranges, three-way splits, values
 * that are not 64 bits and halves that are not 32 bits wide are outside it.
 */

#ifndef STANDARD_STANDARD_VALUE_PAIR_H
#define STANDARD_STANDARD_VALUE_PAIR_H

#include <common/sp.h>

class StandardValuePair;
class StandardValueSegment;

/** @brief Version of the value-pair model, bound into fingerprints. */

#define STANDARD_VALUE_PAIR_VALUE_PAIR_MODEL_VERSION "value-local-pairs-v1"

/** @brief Width of the only value that is paired. */

#define STANDARD_VALUE_PAIR_SUPPORTED_VALUE_WIDTH 64

/** @brief Width of each half, and of the word it is projected into. */

#define STANDARD_VALUE_PAIR_SEGMENT_WIDTH 32

/** @brief Range {msb, lsb} the high half declares. */

extern const int64_t standard_value_pair_high_segment[2];

/** @brief Range {msb, lsb} the low half declares. */

extern const int64_t standard_value_pair_low_segment[2];

/** @brief Why the word-local placement of a high segment may be believed. */

#define STANDARD_VALUE_PAIR_ADJACENT_WORD_PAIR "ADJACENT_WORD_PAIR_64"

/** @brief The only provenance a pairing accepts: the cell's own text. */

#define STANDARD_VALUE_PAIR_DIRECT_TEXT_MATCH "DIRECT_TEXT_MATCH"

/** @brief Reasons a pair is refused. */

#define STANDARD_VALUE_PAIR_NO_LOW_SEGMENT "NO_LOW_SEGMENT"
#define STANDARD_VALUE_PAIR_NO_HIGH_SEGMENT "NO_HIGH_SEGMENT"
#define STANDARD_VALUE_PAIR_AMBIGUOUS_SEGMENTS "AMBIGUOUS_SEGMENTS"
#define STANDARD_VALUE_PAIR_WORDS_NOT_ADJACENT "WORDS_NOT_ADJACENT"
#define STANDARD_VALUE_PAIR_WORD_ORDER_REVERSED "WORD_ORDER_REVERSED"
#define STANDARD_VALUE_PAIR_WORD_IDENTITY_NOT_EXPLICIT "WORD_IDENTITY_NOT_EXPLICIT"
#define STANDARD_VALUE_PAIR_PROVENANCE_NOT_DIRECT "PROVENANCE_NOT_DIRECT"
#define STANDARD_VALUE_PAIR_NO_CANONICAL_SOURCE "NO_CANONICAL_SOURCE"
#define STANDARD_VALUE_PAIR_WORD_WIDTH_UNSUPPORTED "WORD_WIDTH_UNSUPPORTED"
#define STANDARD_VALUE_PAIR_SEGMENT_WIDTH_UNSUPPORTED "SEGMENT_WIDTH_UNSUPPORTED"

/** @brief Which half of the value a segment is. */

enum segment_role {
	SEGMENT_ROLE_HIGH,
	SEGMENT_ROLE_LOW,
};

/**
 * @brief Serialized name of a segment role.
 *
 * @param role  Segment role.
 * @return "HIGH" or "LOW".
 */

const char *segment_role_str(enum segment_role role);

/**
 * @brief Which coordinate system a declared range is expressed in.
 *
 * WORD_LOCAL is the ordinary case: the label's numbers are bit positions in
 * its own word. VALUE_LOCAL means they are positions inside a wider value,
 * and the word-local placement had to be derived.
 */

enum coordinate_domain {
	COORDINATE_DOMAIN_WORD_LOCAL,
	COORDINATE_DOMAIN_VALUE_LOCAL,
};

/**
 * @brief Serialized name of a coordinate domain.
 *
 * @param domain  Coordinate domain.
 * @return "WORD_LOCAL" or "VALUE_LOCAL".
 */

const char *coordinate_domain_str(enum coordinate_domain domain);

/** @brief One half of a value, and the cell that states it. */

class StandardValueSegment {
public:
	const char *cell_id;
	const char *text;
	const char *base;
	int64_t word_index;            /**< Explicit word number, -1 when there is none. */
	int64_t declared_msb;
	int64_t declared_lsb;
	enum segment_role segment_role;
	int64_t segment_index;
	const char *provenance;
	Strv *source_ids;
	const char *range_text;

	/**
	 * @brief Creates an empty segment.
	 *
	 * @return A zeroed segment with an empty source list.
	 */

	static StandardValueSegment *create();

	/**
	 * @brief Whether the declared numbers mean something other than word bits.
	 *
	 * @return true unless the segment declares the low half's range.
	 */

	bool value_local() const;

	/**
	 * @brief Gives the coordinate system the segment's range is expressed in.
	 *
	 * @return VALUE_LOCAL for a value-local segment, else WORD_LOCAL.
	 */

	enum coordinate_domain coordinate_domain() const;

	/**
	 * @brief Serializes a segment.
	 *
	 * @return A dict with one key per field plus "coordinate_domain", enums as their names.
	 */

	sp_val *to_val() const;
};

/** @brief Two segments the document proves are halves of one 64-bit value. */

class StandardValuePair {
public:
	const char *group_id;
	const char *base;
	int64_t value_width;
	StandardValueSegment *high;
	StandardValueSegment *low;
	const char *projection_source;

	/**
	 * @brief Gives what a label names once its range token and punctuation are gone.
	 *
	 * Units stay in. Two halves of one quantity print the same unit, so keeping
	 * it makes a unit that differs a mismatch rather than something to reconcile.
	 *
	 * @param text        Label as printed.
	 * @param range_text  Range token to remove; NULL or "" to remove none.
	 * @return The base name, in upper case with single spaces.
	 */

	static char *normalize_value_base(const char *text, const char *range_text);

	/**
	 * @brief Creates an empty pair.
	 *
	 * @return A zeroed pair whose projection source is STANDARD_VALUE_PAIR_ADJACENT_WORD_PAIR.
	 */

	static StandardValuePair *create();

	/**
	 * @brief Lists the pair's segments, high first.
	 *
	 * @return Vector of StandardValueSegment *.
	 */

	Vec *segments() const;

	/**
	 * @brief Lists the cells of the pair's segments, high first.
	 *
	 * @return The two cell identifiers.
	 */

	Strv *cell_ids() const;

	/**
	 * @brief Counts the pair's segments.
	 *
	 * @return The number of segments.
	 */

	int64_t segment_count() const;

	/**
	 * @brief Indexes the pair's segments by cell.
	 *
	 * @return Map of cell id to StandardValueSegment *.
	 */

	Map *by_cell() const;

	/**
	 * @brief Serializes a pair.
	 *
	 * @return A dict: "group_id", "base", "value_width", "projection_source",
	 *         "segment_count" and "segments".
	 */

	sp_val *to_val() const;

	/**
	 * @brief Finds every 64-bit word pair the diagram proves, and every one it refuses.
	 *
	 * The canonical cell text is what is read, never a label derived from it, so
	 * a pairing is the same fact wherever it is asked for.
	 *
	 * @param bitfield    Bitfield candidate payload (dict); "bit_labels" is read.
	 * @param table       Table payload (dict) with its "rows" and their "cells".
	 * @param word_width  Width of one word; STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH by default.
	 * @param refusals    Receives a list of dicts carrying "reason" and "detail"; may be
	 *                    NULL when not wanted.
	 * @return Vector of StandardValuePair *, ordered by base name; NULL with a
	 *         pending error on failure.
	 * @exception KeyError when the table, a row, a cell or a bit label lacks a required key.
	 */

	static Vec *value_local_pairs(const sp_val *bitfield, const sp_val *table,
						int64_t word_width, sp_val **refusals);

	/**
	 * @brief Gives every paired cell, with the pair it belongs to.
	 *
	 * @param bitfield    Bitfield candidate payload (dict).
	 * @param table       Table payload (dict).
	 * @param word_width  Width of one word; STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH by default.
	 * @return Map of cell id to struct standard_value_pair_member *; NULL with a pending
	 *         error on failure.
	 * @exception KeyError when the table, a row, a cell or a bit label lacks a required key.
	 */

	static Map *pair_segments(const sp_val *bitfield, const sp_val *table,
					    int64_t word_width);
};

/** @brief A paired cell: its segment and the pair the segment belongs to. */

struct standard_value_pair_member {
	StandardValuePair *pair;
	StandardValueSegment *segment;
};

#endif
