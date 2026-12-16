/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Which extracted units belong together, worked out at read time.
 *
 * A table arrives from the extractor in pieces: the caption is one unit and
 * each row another, carrying no link back. The relationship is derived here,
 * never written back, so a caller that ignores this module sees exactly what
 * it saw before.
 *
 * Conservative on purpose. A unit joins a table only if it looks like a row
 * of one -- a leading key and a short name -- and the run stops at the first
 * unit that does not, so a paragraph after the last row ends the table rather
 * than joining it.
 */

#ifndef EVIDENCE_EVIDENCE_GRAPH_H
#define EVIDENCE_EVIDENCE_GRAPH_H

#include <common/sp.h>

class Table;

/**
 * @brief Tells whether a unit looks like a row of a table, rather than prose.
 *
 * The test is the shape the extractor leaves: a key, then a short name. A
 * sentence fails it.
 *
 * @param unit  A unit; anything but a dict is not a row.
 * @return true for a row-shaped unit that is not a caption.
 */

bool evidence_graph_is_row_like(const sp_val *unit);

/**
 * @brief Tells whether a unit is a table caption.
 *
 * @param unit  A unit; anything but a dict is not a caption.
 * @return true for a unit of content type TABLE whose text starts with "table".
 */

bool evidence_graph_is_caption(const sp_val *unit);

/**
 * @brief One caption and the rows derived for it.
 */

class Table {
public:
	sp_val *caption; /**< The caption unit, a dict. */
	sp_val *rows;    /**< List of row units, in reading order. */

	/**
	 * @brief Creates a table with no row yet.
	 *
	 * @param caption  The caption unit.
	 * @return The table.
	 */

	static Table *create(sp_val *caption);

	/**
	 * @brief Gives the section the caption sits in.
	 *
	 * @return The caption's "section", "" when it has none.
	 */

	const char *section() const;

	/**
	 * @brief Gives the caption's source id.
	 *
	 * @return The caption's "source_id", "" when it has none.
	 */

	const char *source_id() const;

	/**
	 * @brief Gives the caption's text on one line.
	 *
	 * @return The text with every whitespace run folded to one space.
	 */

	const char *title() const;

	/**
	 * @brief Gives the provision key of every row, in the order they were read.
	 *
	 * @return The keys (TableRowKey *); NULL with a pending error when
	 *         reading a row's records fails.
	 */

	Vec *keys() const;

	/**
	 * @brief Gives the row unit whose leading key is `key`.
	 *
	 * @param key   The number a row starts with.
	 * @return The first such row; NULL when there is none.
	 */

	sp_val *row_for(int64_t key) const;
};

/**
 * @brief Gives every table recoverable from a sequence of units.
 *
 * Units are ordered by "page" then "unit_position" first, because the
 * extractor's order is the document's. A bounded number of header-shaped
 * units may precede the first row; once rows begin, the first non-row unit
 * ends the table.
 *
 * @param units  List of units; items that are not dicts are skipped.
 * @return The tables (Table *), in document order.
 */

Vec *evidence_graph_tables_in(const sp_val *units);

/**
 * @brief Links rows and captions in both directions.
 *
 * A caption hit can reach its rows, and a row hit keeps the table it came
 * from.
 *
 * @param units       List of units, as for evidence_graph_tables_in().
 * @param to_caption  Receives a dict: row source id -> caption unit.
 * @param to_rows     Receives a dict: caption source id -> list of row units.
 */

void evidence_graph_link(const sp_val *units, sp_val **to_caption, sp_val **to_rows);

#endif
