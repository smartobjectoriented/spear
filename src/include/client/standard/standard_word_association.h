/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Which packet word a field belongs to, taken from what the diagram says.
 *
 * A packet diagram is a stack of words, and a bit range is local to its word.
 * Grouping rows by horizontal band swallows two words set close together, and
 * two good local ranges then look like fields fighting over the same bits.
 * These diagrams carry a Word column, and the document's own word numbers
 * outrank any measurement of where a line sits.
 *
 * Word identity is read, in order, from an explicit word index, from an
 * explicit word label, and only then from the geometric row, recorded as the
 * weaker evidence it is. When a row carries several word numbers and its
 * lines cannot be matched to them one for one, the association is UNKNOWN.
 *
 * This module also decides which cells of a bitfield table are field
 * candidates: a stated range carries its own position, so a cell need not
 * span two ruler labels to name a field. A stated field's label is cut back
 * to the printed lines that are not the ruler's, so a ruler number from the
 * line above does not end up in the field's name.
 */

#ifndef STANDARD_STANDARD_WORD_ASSOCIATION_H
#define STANDARD_STANDARD_WORD_ASSOCIATION_H

#include <common/sp.h>

/** @brief Version of the word-association model, bound into fingerprints. */

#define STANDARD_WORD_ASSOCIATION_WORD_ASSOCIATION_MODEL_VERSION "explicit-words-v1"

/** @brief Warnings an association or a field candidate may carry. */

#define STANDARD_WORD_ASSOCIATION_RULER_LINE_EXCLUDED "ruler_line_excluded"
#define STANDARD_WORD_ASSOCIATION_NO_WORD_INDEX_IN_ROW "no_word_index_in_row"
#define STANDARD_WORD_ASSOCIATION_WORD_LINE_COUNT_MISMATCH "word_line_count_mismatch"
#define STANDARD_WORD_ASSOCIATION_WORD_LINES_NOT_SEPARABLE "word_lines_not_separable"

/** @brief Where a field's word identity came from, strongest first. */

enum association_source {
	ASSOCIATION_SOURCE_EXPLICIT_WORD_INDEX,
	ASSOCIATION_SOURCE_EXPLICIT_WORD_LABEL,
	ASSOCIATION_SOURCE_GEOMETRIC_ROW,
	ASSOCIATION_SOURCE_UNKNOWN,
};

/**
 * @brief Serialized name of an association source.
 *
 * @param source  Association source.
 * @return The enumerator's name without its prefix, e.g. "GEOMETRIC_ROW".
 */

const char *association_source_str(enum association_source source);

/** @brief The sources that come from the document's own word numbers or labels. */

extern const enum association_source standard_word_association_explicit_sources[2];

/** @brief One field's word, and the evidence that put it there. */

struct standard_word_association {
	sp_val *word_index;                      /**< Int, or NULL when there is none. */
	const char *word_label;                  /**< NULL when there is none. */
	enum association_source association_source;
	struct sp_strv *source_cell_ids;
	struct sp_strv *supporting_source_ids;
	struct sp_strv *warnings;
};

/**
 * @brief Creates an empty association.
 *
 * @return An association with no index, no label and empty lists; the caller sets
 *         its source.
 */

struct standard_word_association *standard_word_association_new(void);

/**
 * @brief Whether the word is known at all.
 *
 * @param self  Association.
 * @return true unless the source is UNKNOWN.
 */

bool standard_word_association_resolved(const struct standard_word_association *self);

/**
 * @brief Whether the word comes from the document's own numbering or labelling.
 *
 * @param self  Association.
 * @return true for an explicit word index or word label.
 */

bool standard_word_association_explicit(const struct standard_word_association *self);

/**
 * @brief Gives what two fields must share to be able to overlap at all.
 *
 * @param self  Association.
 * @return A list of two items: the word index (int or None) and the word label
 *         (str or None).
 */

sp_val *standard_word_association_key(const struct standard_word_association *self);

/**
 * @brief Serializes an association.
 *
 * @param self  Association.
 * @return A dict with one key per field, the source as its name, lists as lists.
 */

sp_val *standard_word_association_to_val(const struct standard_word_association *self);

/**
 * @brief Gives the association of a cell whose word nothing establishes.
 *
 * @return A shared association with no index, no label and the UNKNOWN source; it
 *         must not be modified.
 */

const struct standard_word_association *standard_word_association_unresolved(void);

/**
 * @brief Whether a text is a size rather than an identity: the number comes before the noun.
 *
 * @param text  Cell text.
 * @return true for texts such as "2 Words".
 */

bool standard_word_association_is_word_count(const char *text);

/**
 * @brief Finds the bare "Word" heading of a word column, if the diagram has one.
 *
 * @param table  Table payload (dict) with its "rows" and their "cells".
 * @return The heading cell (a dict of the table), leftmost then topmost; NULL when
 *         there is none. NULL is also the error return: test sp_err().
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

sp_val *standard_word_association_word_heading(const sp_val *table);

/**
 * @brief Finds the heading of the word column and the cells of word numbers under it.
 *
 * Matched by horizontal overlap rather than by column index: the heading is a
 * word and the values are digits, so the column pass often splits them even
 * though the page has them in one column.
 *
 * @param table    Table payload (dict) with its "rows" and their "cells".
 * @param heading  Receives the heading cell, NULL when the diagram has none; may be
 *                 NULL when not wanted.
 * @return A list of the word-number cells (dicts of the table), empty without a
 *         heading; NULL with a pending error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

sp_val *standard_word_association_word_index_cells(const sp_val *table, sp_val **heading);

/** @brief The vertical strip the visible ruler is printed in. */

struct standard_word_association_band {
	double top;
	double bottom;
};

/**
 * @brief Whether a cell is a run of ruler numbers rather than something named.
 *
 * The column pass can pull several ruler positions into one cell, which then
 * looks like a label the diagram never positioned. The test is narrow: apart
 * from a leading word-column heading every token is an integer, there are at
 * least two, all are plausible bit numbers, they step by exactly one in a
 * single direction, and the cell sits on the ruler's own printed line.
 * Anything else is kept as possibly meaningful.
 *
 * @param text  Cell text.
 * @param box   List of four numbers: the cell's bounding box; NULL when unknown.
 * @param band  The ruler's strip; NULL when the diagram shows no ruler.
 * @return true when the cell is ruler; false whenever box or band is NULL.
 */

bool standard_word_association_is_pure_numeric_ruler_cell(const char *text, const sp_val *box,
		const struct standard_word_association_band *band);

/**
 * @brief Gives every cell of a bitfield table the word it belongs to.
 *
 * @param table  Table payload (dict) with its "rows" and their "cells".
 * @return Map of cell id to struct standard_word_association *; NULL with a pending
 *         error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

struct sp_map *standard_word_association_associate_words(const sp_val *table);

/**
 * @brief Lists every word box the extractor found on one page, in no particular order.
 *
 * @param layout  Layout payload (dict) with its "pages"; NULL when there is none.
 * @param page    Page number.
 * @return A list of word dicts, empty when the layout or the page is missing.
 */

sp_val *standard_word_association_page_words(const sp_val *layout, int64_t page);

/**
 * @brief Finds the vertical strip the visible ruler is printed in, from the labels themselves.
 *
 * @param bit_labels  List of bit-label dicts, each with a "bbox"; NULL reads as empty.
 * @return The strip; NULL when there are no labels. NULL is also the error return:
 *         test sp_err().
 * @exception KeyError when a label has no "bbox".
 */

struct standard_word_association_band *standard_word_association_ruler_band(
		const sp_val *bit_labels);

/**
 * @brief Rebuilds a label without the words that sat on the ruler's printed line.
 *
 * Only lines that actually overlap the ruler are dropped, so a genuine label
 * that wraps onto a second line keeps both of them.
 *
 * @param text   Cell text.
 * @param box    List of four numbers: the cell's bounding box.
 * @param words  List of word dicts of the page, each with "bbox" and "text".
 * @param band   The ruler's strip; NULL when the diagram shows no ruler.
 * @return The rebuilt label; NULL when there is nothing to do: no raw geometry, no
 *         ruler band, a single printed line, or every line is the ruler's. NULL is
 *         also the error return: test sp_err().
 * @exception KeyError when a word lacks a required key.
 */

char *standard_word_association_isolate_from_ruler_line(const char *text, const sp_val *box,
		const sp_val *words, const struct standard_word_association_band *band);

/** @brief A cell that could be a semantic field, and the evidence it carries. */

struct field_candidate {
	int64_t index;
	const char *cell_id;
	const char *text;
	int64_t row_index;
	int64_t column_index;
	sp_val *covered_labels;       /**< List of int. */
	struct sp_strv *source_ids;
	const char *provenance;
	bool from_geometric_span;
	struct sp_strv *warnings;
};

/**
 * @brief Creates an empty field candidate.
 *
 * @return A zeroed candidate with empty lists.
 */

struct field_candidate *field_candidate_new(void);

/**
 * @brief Lists the cited cells the diagram shows as names but never positions.
 *
 * These are what a normative rule elsewhere may be talking about. A cell is
 * offered only if it is cited, is not the ruler or the word column, and is
 * not already a field candidate in its own right.
 *
 * @param bitfield  Bitfield candidate payload (dict); "bit_labels" and "spans" are read.
 * @param table     Table payload (dict) with its "rows" and their "cells".
 * @param words     List of word dicts of the page; NULL reads as empty.
 * @return A list of cells (dicts of the table) ordered by row then column; NULL with
 *         a pending error on failure.
 * @exception KeyError when the table, a row, a cell, a span or a label lacks a required key.
 */

sp_val *standard_word_association_unpositioned_labels(const sp_val *bitfield,
		const sp_val *table, const sp_val *words);

/**
 * @brief Lists every cell that could name a field: measured spans, then stated ranges.
 *
 * The geometric spans come first and keep their order, so a role list stays
 * aligned with what an operator saw. After them come cells the ruler never
 * reached but whose label states its bits. Given the page's raw word boxes, a
 * stated field's label is also cut back to its own printed line.
 *
 * The value-local cells, whose range is stated in the coordinates of a wider
 * value and has since been proved to belong to a word, are appended next, and
 * the cells a normative rule has positioned from outside the diagram come
 * last, so no candidate a reviewer already saw changes position.
 *
 * @param bitfield           Bitfield candidate payload (dict); "bit_labels" and "spans"
 *                           are read.
 * @param table              Table payload (dict) with its "rows" and their "cells".
 * @param words              List of word dicts of the page; NULL reads as empty.
 * @param prose_cells        Cell ids positioned by a normative rule; NULL reads as empty.
 * @param value_local_cells  Cell ids of proved value-local halves; NULL reads as empty.
 * @return Vector of struct field_candidate *, each with its index in the vector; NULL
 *         with a pending error on failure.
 * @exception KeyError when the table, a row, a cell, a span or a label lacks a required key.
 */

struct sp_vec *standard_word_association_field_candidates(const sp_val *bitfield,
		const sp_val *table, const sp_val *words, const struct sp_set *prose_cells,
		const struct sp_set *value_local_cells);

#endif
