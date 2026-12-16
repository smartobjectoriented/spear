/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Which extracted units belong together, worked out at read time.
 *
 * A unit joins a table only if it looks like a row of one, and the run stops
 * at the first unit that does not. Nothing is written back to the corpus.
 */

#include <client/evidence/evidence_graph.h>

#include <client/normative/provision_identity.h>
#include <common/sp_re.h>

/* A caption: a table unit whose text is a caption and little else. */

#define CAPTION "^\\s*table\\b"

/*
 * How far a table's rows may sit from its caption. A table continues onto
 * the next page; it does not continue into the next section.
 */

#define MAX_PAGE_SPAN 1

/*
 * A table is caption, then a column header, then rows. The header is not
 * row-shaped, so a bounded number of header-shaped units may precede the
 * first row; once rows begin, the first non-row unit ends the table.
 */

#define HEADER_TOLERANCE 2

/*
 * What may be tolerated before the first row: short, and not a sentence.
 * Prose is neither, which is what keeps a paragraph from being swallowed.
 */

#define HEADER_MAX_CHARS 80

/**
 * @brief Folds every whitespace run of a text to one space and trims it.
 *
 * @param text  Text; NULL reads as "".
 * @return The folded text.
 */

static const char *clean(const char *text)
{
	return sp_join(" ", sp_split(sp_or(text, ""), NULL));
}

/**
 * @brief Gives a value of a unit as text, "" when it is missing or falsy.
 *
 * @param unit  The unit.
 * @param key   The field.
 * @return The text.
 */

static const char *text_of(const sp_val *unit, const char *key)
{
	sp_val *value = spv_get(unit, key);

	return spv_truthy(value) ? spv_to_str(value) : "";
}

/**
 * @brief Tells whether a unit may be a column header before the first row.
 *
 * @param unit  The unit.
 * @return true for a short text without a full stop.
 */

static bool header_like(const sp_val *unit)
{
	const char *text = clean(spv_as_str(spv_get(unit, "text")));

	return !sp_empty(text) && sp_cplen(text) <= HEADER_MAX_CHARS && !strchr(text, '.');
}

/**
 * @brief Gives a unit's content type in upper case, "" when it has none.
 *
 * @param unit  The unit.
 * @return The content type.
 */

static const char *content_type(const sp_val *unit)
{
	return sp_upper(spv_str_or(spv_get(unit, "content_type"), ""));
}

/**
 * @brief Tells whether a unit looks like a row of a table, rather than prose.
 *
 * The test is the shape the extractor leaves: a key, then a short name. A
 * sentence fails it.
 *
 * @param unit  A unit; anything but a dict is not a row.
 * @return true for a row-shaped unit that is not a caption.
 */

bool evidence_graph_is_row_like(const sp_val *unit)
{
	const char *type, *text;

	if (!spv_is_dict(unit))
		return false;

	type = content_type(unit);

	if (!sp_streq(type, "UNKNOWN") && !sp_streq(type, "TABLE") && !sp_streq(type, ""))
		return false;

	text = clean(spv_as_str(spv_get(unit, "text")));

	return provision_identity_table_row_match(text, NULL, NULL) &&
	       !Re::match_p(CAPTION, SP_RE_I, text);
}

/**
 * @brief Tells whether a unit is a table caption.
 *
 * @param unit  A unit; anything but a dict is not a caption.
 * @return true for a unit of content type TABLE whose text starts with "table".
 */

bool evidence_graph_is_caption(const sp_val *unit)
{
	if (!spv_is_dict(unit))
		return false;

	return sp_streq(content_type(unit), "TABLE") &&
	       Re::match_p(CAPTION, SP_RE_I, clean(spv_as_str(spv_get(unit, "text"))));
}

/**
 * @brief Creates a table with no row yet.
 *
 * @param caption  The caption unit.
 * @return The table.
 */

Table *Table::create(sp_val *caption)
{
	Table *self = SP_NEW(Table);

	self->caption = caption;
	self->rows = spv_list();

	return self;
}

/**
 * @brief Gives the section the caption sits in.
 *
 * @return The caption's "section", "" when it has none.
 */

const char *Table::section() const
{
	return text_of(this->caption, "section");
}

/**
 * @brief Gives the caption's source id.
 *
 * @return The caption's "source_id", "" when it has none.
 */

const char *Table::source_id() const
{
	return text_of(this->caption, "source_id");
}

/**
 * @brief Gives the caption's text on one line.
 *
 * @return The text with every whitespace run folded to one space.
 */

const char *Table::title() const
{
	return clean(spv_as_str(spv_get(this->caption, "text")));
}

/**
 * @brief Gives the provision key of every row, in the order they were read.
 *
 * @return The keys (TableRowKey *); NULL with a pending error when
 *         reading a row's records fails.
 */

Vec *Table::keys() const
{
	const char *identity = provision_identity_table_identity(this->caption);
	Vec *found = Vec::create();
	sp_val *row;
	size_t i;

	SPV_LIST_FOREACH(this->rows, row) {
		Vec *records = provision_identity_records_from_unit(row, identity);

		if (!records && sp_err())
			return NULL;

		for (i = 0; records && i < records->len; i++) {
			const ProvisionRecord *record = static_cast<const ProvisionRecord*>(records->items[i]);
			const TableRowKey *key = TableRowKey::of(record->key);

			if (key)
				found->push((void *)key);
		}
	}

	return found;
}

/**
 * @brief Gives the row unit whose leading key is `key`.
 *
 * @param key   The number a row starts with.
 * @return The first such row; NULL when there is none.
 */

sp_val *Table::row_for(int64_t key) const
{
	sp_val *row;

	SPV_LIST_FOREACH(this->rows, row) {
		int64_t found;

		if (provision_identity_table_row_match(clean(spv_as_str(spv_get(row, "text"))),
						       &found, NULL) &&
		    found == key)
			return row;
	}

	return NULL;
}

/**
 * @brief Gives a field of a unit for ordering: the value, or 0 when it is falsy.
 *
 * @param unit  The unit.
 * @param key   The field.
 * @return The value to compare.
 */

static sp_val *or_zero(const sp_val *unit, const char *key)
{
	sp_val *value = spv_get(unit, key);

	return spv_truthy(value) ? value : spv_int(0);
}

/**
 * @brief Orders two units by page, then by position in the page.
 *
 * @param a    First unit (sp_val *).
 * @param b    Second unit.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison does.
 */

static int document_order(const void *a, const void *b, void *ctx)
{
	int by_page = spv_cmp(or_zero(static_cast<const sp_val*>(a), "page"), or_zero(static_cast<const sp_val*>(b), "page"));

	if (by_page)
		return by_page;

	return spv_cmp(or_zero(static_cast<const sp_val*>(a), "unit_position"), or_zero(static_cast<const sp_val*>(b), "unit_position"));
}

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

Vec *evidence_graph_tables_in(const sp_val *units)
{
	Vec *ordered = Vec::create();
	Vec *found = Vec::create();
	Table *current = NULL;
	int header_budget = 0;
	sp_val *unit;
	size_t i;

	SPV_LIST_FOREACH(units, unit) {
		if (spv_is_dict(unit))
			ordered->push(unit);
	}

	ordered->sort(document_order, NULL);

	for (i = 0; i < ordered->len; i++) {
		bool same_section, near;
		double page;

		unit = static_cast<sp_val*>(ordered->items[i]);

		if (evidence_graph_is_caption(unit)) {
			current = Table::create(unit);
			header_budget = HEADER_TOLERANCE;
			found->push(current);
			continue;
		}

		if (!current)
			continue;

		same_section = sp_streq(text_of(unit, "section"), current->section());
		page = spv_as_float(or_zero(unit, "page"), 0.0) -
		       spv_as_float(or_zero(current->caption, "page"), 0.0);
		near = (page < 0 ? -page : page) <= MAX_PAGE_SPAN;

		if (same_section && near && evidence_graph_is_row_like(unit)) {
			spv_append(current->rows, unit);

			/* Rows have begun; no more tolerance. */

			header_budget = 0;
		} else if (!spv_len(current->rows) && header_budget && same_section && near &&
			   header_like(unit)) {
			/* A column header, not the end. */

			header_budget--;
		} else {
			/*
			 * The run has ended. A later row-shaped unit belongs to
			 * whatever comes next, not to this caption.
			 */

			current = NULL;
		}
	}

	return found;
}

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

void evidence_graph_link(const sp_val *units, sp_val **to_caption, sp_val **to_rows)
{
	Vec *tables = evidence_graph_tables_in(units);
	sp_val *row;
	size_t i;

	*to_caption = spv_dict();
	*to_rows = spv_dict();

	for (i = 0; i < tables->len; i++) {
		Table *table = static_cast<Table*>(tables->items[i]);

		spv_set(*to_rows, table->source_id(), spv_copy(table->rows));

		SPV_LIST_FOREACH(table->rows, row)
			spv_set(*to_caption, text_of(row, "source_id"), table->caption);
	}
}
