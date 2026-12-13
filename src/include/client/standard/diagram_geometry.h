/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The diagram cells behind a flattened columnar unit, read back out of layout.
 *
 * A fetched unit hands the model a packet diagram's row as one line of text,
 * where two cells printed side by side, each with its own value-local range,
 * read like one description. The geometry was never lost: it is in the
 * store's own layout artifact, word by word with bounding boxes. This module
 * reads it, joins it to a fetched unit by page and text, and reports the
 * cells. It writes nothing, re-extracts nothing and asks nothing of the PDF.
 *
 * A cell's printed range is local to that cell. Turning two local ranges into
 * one global layout requires a normative statement about how the cells
 * compose, and where the document does not make one, neither does this.
 */

#ifndef STANDARD_DIAGRAM_GEOMETRY_H
#define STANDARD_DIAGRAM_GEOMETRY_H

#include <common/sp.h>

#define DIAGRAM_GEOMETRY_DIAGRAM_CELL "DIAGRAM_CELL"
#define DIAGRAM_GEOMETRY_CELL_LOCAL_FIELD_RANGE "CELL_LOCAL_FIELD_RANGE"

/** Name of the layout artifact inside a revision's directory. */

#define DIAGRAM_GEOMETRY_LAYOUT_ARTIFACT "layout.json"

/** One diagram cell, with the box it was printed in. */

struct cell {
	const char *label;	/**< the line's text without its range */
	const char *text;	/**< the layout line as printed */
	int64_t msb;		/**< high bit of the range, local to the cell */
	int64_t lsb;		/**< low bit of the range, local to the cell */
	int64_t page;
	int64_t block;		/**< index of the layout block, -1 when unknown */
	int64_t line;		/**< index of the line in its block, -1 when unknown */
	sp_val *bbox;		/**< list of four numbers: x0, y0, x1, y1 */
	const char *source_id;	/**< unit the cell was joined to; defaults to "" */
	const char *range_text;	/**< the range as printed; defaults to "" */
};

/**
 * @brief Allocates a cell holding the defaults.
 *
 * @return The cell; its required fields are zero until the caller sets them.
 */

struct cell *cell_new(void);

/**
 * @brief Gives the name a cell is matched by.
 *
 * @param self  Cell.
 * @return The label in lower case, reduced to its ASCII letters and digits.
 */

char *cell_key(const struct cell *self);

/**
 * @brief Gives the horizontal span a cell occupies, which is its identity.
 *
 * @param self  Cell.
 * @return A list of two numbers: the left and right edges of the box.
 */

sp_val *cell_column(const struct cell *self);

/**
 * @brief Says where in the layout a cell was read.
 *
 * @param self  Cell.
 * @return A dict: source_id, page, block, line, bbox, text, range_text.
 */

sp_val *cell_provenance(const struct cell *self);

/**
 * @brief Locates the layout artifact of a revision in the standards store.
 *
 * @param standard_id  Standard.
 * @param revision     Revision of that standard.
 * @return "<standards root>/<standard_id>/<revision>/layout.json".
 */

char *diagram_geometry_layout_path(const char *standard_id, const char *revision);

/**
 * @brief Reads the fingerprint of a revision's layout artifact.
 *
 * The answers for the last few revisions asked about are kept, so the
 * artifact is not read again on each call.
 *
 * @param standard_id  Standard.
 * @param revision     Revision of that standard.
 * @return The fingerprint; "" when the revision has no layout artifact or
 *         the artifact records none. NULL with a pending error on failure.
 * @exception JSONDecodeError when the artifact is not valid JSON.
 * @exception OSError when the artifact cannot be read.
 */

const char *diagram_geometry_layout_fingerprint(const char *standard_id,
						const char *revision);

/**
 * @brief Finds the diagram cells whose printed text a flattened unit is made of.
 *
 * A layout line qualifies when its words appear in the unit's own text, so
 * the join is the document's own words, and when exactly one stated range is
 * accepted in it. A line of ruler digits carries no name and is skipped.
 *
 * @param unit         Fetched unit, a dict with "page", "text" and
 *                     "source_id"; anything else yields no cell.
 * @param standard_id  Standard the unit belongs to.
 * @param revision     Revision of that standard.
 * @return The cells, top to bottom then left to right (struct cell *); empty
 *         when the unit has no page or text or the revision no layout. NULL
 *         with a pending error on failure.
 * @exception JSONDecodeError when the layout artifact is not valid JSON.
 * @exception OSError when the layout artifact cannot be read.
 */

struct sp_vec *diagram_geometry_cells_for_unit(const sp_val *unit, const char *standard_id,
					       const char *revision);

/** Two cells whose printed columns do not overlap. */

struct diagram_geometry_independent_pair {
	const struct cell *first;
	const struct cell *second;
};

/**
 * @brief Pairs the cells that are separate fields.
 *
 * Cells whose printed columns do not overlap are separate fields.
 *
 * @param cells  Cells of one unit (struct cell *).
 * @return Every such pair, the earlier cell first
 *         (struct diagram_geometry_independent_pair *).
 */

struct sp_vec *diagram_geometry_independent(const struct sp_vec *cells);

#endif
