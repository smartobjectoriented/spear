/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Bit positions the document states in its own words.
 *
 * A field label is centred inside its field, so measuring its box gives an
 * association, not a boundary. Where the label states a range, that range is
 * the authority: it outranks any geometry, and geometry is kept only for the
 * audit trail. When the two disagree the disagreement is recorded and the
 * text wins.
 *
 * Nothing here reads meaning out of prose. A small set of range syntaxes is
 * recognised, only where bit positions could plausibly be stated, and
 * everything else is refused.
 */

#ifndef STANDARD_STANDARD_STATED_RANGE_H
#define STANDARD_STANDARD_STATED_RANGE_H

#include <common/sp.h>

/** @brief Version of the stated-range model, bound into fingerprints. */

#define STANDARD_STATED_RANGE_STATED_RANGE_MODEL_VERSION "stated-ranges-v1"

/** @brief Highest number that is still read as a bit position. */

#define STANDARD_STATED_RANGE_MAX_BIT 63

/** @brief Width of one row of a packet diagram, when the caller has no other. */

#define STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH 32

/** @brief Warning vocabulary, so a reviewer sees the same word every time. */

#define STANDARD_STATED_RANGE_NO_BITFIELD_CONTEXT "NO_BITFIELD_CONTEXT"
#define STANDARD_STATED_RANGE_DISQUALIFYING_CONTEXT "DISQUALIFYING_CONTEXT"
#define STANDARD_STATED_RANGE_UNIT_FOLLOWS_RANGE "UNIT_FOLLOWS_RANGE"
#define STANDARD_STATED_RANGE_COUNT_DESCRIPTOR "COUNT_DESCRIPTOR"
#define STANDARD_STATED_RANGE_AMBIGUOUS_ASCENDING_RANGE "AMBIGUOUS_ASCENDING_RANGE"
#define STANDARD_STATED_RANGE_RANGE_OUT_OF_BOUNDS "RANGE_OUT_OF_BOUNDS"
#define STANDARD_STATED_RANGE_RANGE_EXCEEDS_WORD_WIDTH "RANGE_EXCEEDS_WORD_WIDTH"
#define STANDARD_STATED_RANGE_RANGE_OUTSIDE_RULER "RANGE_OUTSIDE_RULER"
#define STANDARD_STATED_RANGE_GEOMETRY_RANGE_CONFLICT "GEOMETRY_RANGE_CONFLICT"
#define STANDARD_STATED_RANGE_PROSE_CONTEXT "PROSE_CONTEXT"

/** @brief Syntax a range token was written in. */

enum syntax_kind {
	SYNTAX_KIND_PAREN_DASH,
	SYNTAX_KIND_PAREN_DOTDOT,
	SYNTAX_KIND_BRACKET_COLON,
	SYNTAX_KIND_BRACKET_DASH,
	SYNTAX_KIND_ANGLE_COLON,
	SYNTAX_KIND_BITS_DASH,
	SYNTAX_KIND_BITS_THROUGH,
	SYNTAX_KIND_BITS_SINGLE,
};

/**
 * @brief Serialized name of a syntax kind.
 *
 * @param kind  Syntax kind.
 * @return The enumerator's name without its prefix, e.g. "PAREN_DASH".
 */

const char *syntax_kind_str(enum syntax_kind kind);

/** @brief Whether a range token was believed. */

enum range_status {
	RANGE_STATUS_ACCEPTED,
	RANGE_STATUS_REJECTED,
};

/**
 * @brief Serialized name of a range status.
 *
 * @param status  Range status.
 * @return "ACCEPTED" or "REJECTED".
 */

const char *range_status_str(enum range_status status);

/** @brief Whether a range fits inside one word of the diagram. */

enum range_domain {
	RANGE_DOMAIN_WORD_LOCAL,
	RANGE_DOMAIN_EXCEEDS_WORD_WIDTH,
};

/**
 * @brief Serialized name of a range domain.
 *
 * @param domain  Range domain.
 * @return "WORD_LOCAL" or "EXCEEDS_WORD_WIDTH".
 */

const char *range_domain_str(enum range_domain domain);

/** @brief What the visible ruler says about a stated range. */

enum ruler_agreement {
	RULER_AGREEMENT_INSIDE_RULER,
	RULER_AGREEMENT_OUTSIDE_RULER,
	RULER_AGREEMENT_NO_RULER,
	RULER_AGREEMENT_RULER_UNTRUSTED,
};

/**
 * @brief Serialized name of a ruler agreement.
 *
 * @param agreement  Ruler agreement.
 * @return The enumerator's name without its prefix, e.g. "INSIDE_RULER".
 */

const char *ruler_agreement_str(enum ruler_agreement agreement);

/** @brief How the measured span compares with a stated range. */

enum geometry_agreement {
	GEOMETRY_AGREEMENT_AGREES,
	GEOMETRY_AGREEMENT_PARTIAL_OVERLAP,
	GEOMETRY_AGREEMENT_CONTRADICTS,
	GEOMETRY_AGREEMENT_GEOMETRY_NOT_MEANINGFUL,
};

/**
 * @brief Serialized name of a geometry agreement.
 *
 * @param agreement  Geometry agreement.
 * @return The enumerator's name without its prefix, e.g. "PARTIAL_OVERLAP".
 */

const char *geometry_agreement_str(enum geometry_agreement agreement);

/** @brief Order in which a range token wrote its two numbers. */

enum stated_order {
	STATED_ORDER_HIGH_FIRST,
	STATED_ORDER_LOW_FIRST,
	STATED_ORDER_SINGLE,
};

/**
 * @brief Serialized name of a stated order.
 *
 * @param order  Stated order.
 * @return "HIGH_FIRST", "LOW_FIRST" or "SINGLE".
 */

const char *stated_order_str(enum stated_order order);

/**
 * @brief Whether the text before a range points at a numbered part of the document.
 *
 * A noun like "figure" disqualifies a range when it is referring, not merely
 * because it turns up in a field's name: "Noise Figure" is a name, while
 * "Figure 3-1", "Fig. 2" and a bare "Figure" with a range hung off it are
 * references.
 *
 * @param before  Text that precedes the range token.
 * @return true when that text reads as a document reference.
 */

bool standard_stated_range_is_document_reference(const char *before);

/**
 * @brief Whether a cell reads as a sentence rather than as a field label.
 *
 * @param text  Cell text.
 * @return true for a sentence or an over-long label.
 */

bool standard_stated_range_reads_as_prose(const char *text);

/**
 * @brief Whether a piece of text talks about bits at all.
 *
 * @param text  Text to inspect.
 * @return true when it names bits, an MSB or an LSB.
 */

bool standard_stated_range_mentions_bits(const char *text);

/**
 * @brief Whether a text is a word, byte or octet count, which is never a bit range.
 *
 * @param text  Text to inspect.
 * @return true when it has the shape "(2 Words, ...".
 */

bool standard_stated_range_is_count_descriptor(const char *text);

/**
 * @brief Whether a run of visible labels is a whole ruler rather than a piece of one.
 *
 * A whole ruler runs from zero to one below a power-of-two width and has every
 * position in between. A fragment cannot be used to decide that a stated range
 * lies outside the diagram.
 *
 * @param labels      List of int: the visible ruler labels. NULL reads as empty.
 * @param word_width  Width of one word; STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH by default.
 * @return true when the labels form a whole ruler.
 */

bool standard_stated_range_ruler_is_trusted(const sp_val *labels, int64_t word_width);

/** @brief What the surroundings say about whether bit positions are being stated. */

struct range_context {
	bool in_bitfield_region;
	sp_val *ruler_labels;   /**< List of int; NULL reads as empty. */
	bool bit_terminology;
	int64_t word_width;
};

/**
 * @brief Creates a context that vouches for nothing.
 *
 * @return A context with no region, no ruler, no terminology and the default word width.
 */

struct range_context *range_context_new(void);

/**
 * @brief Whether anything in the context says bits are being discussed.
 *
 * @param self  Context.
 * @return true when a region, a ruler or bit terminology is present.
 */

bool range_context_bitfield_like(const struct range_context *self);

/** @brief One range token, normalized, with the reason it was kept or refused. */

struct parsed_bit_range {
	const char *range_text;
	int64_t high_bit;
	int64_t low_bit;
	int64_t width;
	enum syntax_kind syntax_kind;
	enum stated_order stated_order;
	enum range_domain domain;
	enum range_status status;
	int64_t start;             /**< Offset of the token in the text, in code points. */
	int64_t end;               /**< Offset just past the token, in code points. */
	struct sp_strv *warnings;
};

/**
 * @brief Creates an empty parsed range.
 *
 * @return A zeroed range with an empty warning list.
 */

struct parsed_bit_range *parsed_bit_range_new(void);

/**
 * @brief Serializes a parsed range.
 *
 * @param self  Parsed range.
 * @return A dict with one key per field, enums as their names, warnings as a list.
 */

sp_val *parsed_bit_range_to_val(const struct parsed_bit_range *self);

/**
 * @brief Finds every range token in a text, accepted or refused, in reading order.
 *
 * Refused tokens are returned too: a reviewer needs to see that something
 * range-shaped was found and why it was not believed.
 *
 * @param text     Text to parse.
 * @param context  Surroundings of the text; NULL for a context that vouches for nothing.
 * @return Vector of struct parsed_bit_range *.
 */

struct sp_vec *standard_stated_range_parse_stated_ranges(const char *text,
		const struct range_context *context);

/**
 * @brief Finds the range tokens of a text that were accepted.
 *
 * @param text     Text to parse.
 * @param context  Surroundings of the text; NULL for a context that vouches for nothing.
 * @return Vector of struct parsed_bit_range *, all with status ACCEPTED.
 */

struct sp_vec *standard_stated_range_accepted_ranges(const char *text,
		const struct range_context *context);

/**
 * @brief Builds the label without its range token.
 *
 * @param text    Normative label, left unchanged.
 * @param parsed  Range token found in that label.
 * @return The label for display; the stripped text itself when nothing else remains.
 */

char *standard_stated_range_display_label(const char *text,
		const struct parsed_bit_range *parsed);

/**
 * @brief Says whether a visible ruler vouches for a stated range, if one can.
 *
 * @param parsed      Stated range.
 * @param labels      List of int: the visible ruler labels. NULL reads as empty.
 * @param word_width  Width of one word; STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH by default.
 * @return The ruler's verdict.
 */

enum ruler_agreement standard_stated_range_agreement_with_ruler(
		const struct parsed_bit_range *parsed, const sp_val *labels,
		int64_t word_width);

/**
 * @brief Compares the measured span with a stated range, for the audit trail only.
 *
 * @param parsed          Stated range.
 * @param covered_labels  List of int: ruler labels the cell's box covers. NULL reads as empty.
 * @param ruler_trusted   Whether the ruler is a whole one.
 * @return How the two compare.
 */

enum geometry_agreement standard_stated_range_agreement_with_geometry(
		const struct parsed_bit_range *parsed, const sp_val *covered_labels,
		bool ruler_trusted);

/** @brief A stated range tied to the canonical cell and sources it was read from. */

struct standard_stated_bit_range {
	const char *raw_source_cell_id;
	struct sp_strv *supporting_source_ids;
	const char *provenance_grade;
	const char *normative_label;
	const char *display_label;
	const char *range_text;
	int64_t high_bit;
	int64_t low_bit;
	int64_t width;
	enum syntax_kind syntax_kind;
	enum stated_order stated_order;
	enum range_domain domain;
	enum ruler_agreement ruler_agreement;
	enum geometry_agreement geometry_agreement;
	bool geometry_conflict;
	enum range_status status;
	struct sp_strv *warnings;
};

/**
 * @brief Creates an empty stated range.
 *
 * @return A zeroed range with empty source and warning lists.
 */

struct standard_stated_bit_range *standard_stated_bit_range_new(void);

/**
 * @brief Whether the range itself can state a word-local position.
 *
 * @param self  Stated range.
 * @return true when accepted, word-local and not outside the ruler.
 */

bool standard_stated_bit_range_positional(const struct standard_stated_bit_range *self);

/**
 * @brief Whether the range is positional and cited.
 *
 * Promotion needs both; showing a reviewer does not.
 *
 * @param self  Stated range.
 * @return true when positional with at least one supporting source.
 */

bool standard_stated_bit_range_promotable(const struct standard_stated_bit_range *self);

/**
 * @brief Serializes a stated range.
 *
 * @param self  Stated range.
 * @return A dict with one key per field, enums as their names, lists as lists.
 */

sp_val *standard_stated_bit_range_to_val(const struct standard_stated_bit_range *self);

/**
 * @brief Binds every range token in one cell to the cell's canonical provenance.
 *
 * @param text            Cell text, the normative label.
 * @param cell_id         Identifier of the cell.
 * @param source_ids      Canonical sources the cell cites. NULL reads as empty.
 * @param provenance      Provenance grade of the cell.
 * @param context         Surroundings of the cell; NULL for a context that vouches for nothing.
 * @param covered_labels  List of int: ruler labels the cell's box covers. NULL reads as empty.
 * @return Vector of struct standard_stated_bit_range *, in reading order.
 */

struct sp_vec *standard_stated_range_stated_ranges_for_cell(const char *text,
		const char *cell_id, const struct sp_strv *source_ids,
		const char *provenance, const struct range_context *context,
		const sp_val *covered_labels);

#endif
