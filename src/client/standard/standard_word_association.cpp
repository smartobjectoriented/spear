/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Which packet word a field belongs to, read from the diagram's own word
 * column or word markers before any geometry, and which cells of a bitfield
 * table can name a field at all.
 */

#include <client/standard/standard_word_association.h>

#include <common/sp.h>
#include <common/sp_re.h>
#include <client/standard/standard_stated_range.h>

/*
 * The bare noun heading a column of word numbers. "1 Word" and "2 Words" are
 * counts and never match this, because a count puts its number first.
 */

#define WORD_HEADING "^words?(?:\\s*(?:#|no\\.?|number|index))?$"

/* A marker naming its own word, wherever it sits. */

#define INLINE_WORD_INDEX "^word\\s+(\\d{1,3})$"
#define INLINE_WORD_LABEL "^word\\s+([A-Za-z][A-Za-z0-9_\\-]{0,30})$"

/* A cell of the word column: one or more word numbers, nothing else. */

#define WORD_TOKENS "^\\d{1,3}(?:\\s+\\d{1,3})*$"
#define RULER_LABEL "^\\d{1,3}$"

/*
 * A ruler prints one number per position, but the column pass can gather a
 * run of them into one cell. Such a cell is still ruler, not a name.
 */

#define MIN_RULER_RUN 2

/* A word number is a small number. A four-digit one is something else. */

#define MAX_WORD_INDEX 999

/*
 * A cell taller than this multiple of the row's usual line height covers
 * more than one line, so it cannot be assigned to one of them.
 */

#define MULTI_LINE_HEIGHT 1.5

const enum association_source standard_word_association_explicit_sources[2] = {
	ASSOCIATION_SOURCE_EXPLICIT_WORD_INDEX,
	ASSOCIATION_SOURCE_EXPLICIT_WORD_LABEL,
};

/**
 * @brief Serialized name of an association source.
 *
 * @param source  Association source.
 * @return The enumerator's name without its prefix, e.g. "GEOMETRIC_ROW".
 */

const char *association_source_str(enum association_source source)
{
	switch (source) {
	case ASSOCIATION_SOURCE_EXPLICIT_WORD_INDEX:
		return "EXPLICIT_WORD_INDEX";
	case ASSOCIATION_SOURCE_EXPLICIT_WORD_LABEL:
		return "EXPLICIT_WORD_LABEL";
	case ASSOCIATION_SOURCE_GEOMETRIC_ROW:
		return "GEOMETRIC_ROW";
	case ASSOCIATION_SOURCE_UNKNOWN:
		return "UNKNOWN";
	}

	return "";
}

/**
 * @brief Creates an empty association.
 *
 * @return An association with no index, no label and empty lists; the caller sets
 *         its source.
 */

struct standard_word_association *standard_word_association_new(void)
{
	struct standard_word_association *self = SP_NEW(struct standard_word_association);

	self->association_source = ASSOCIATION_SOURCE_UNKNOWN;
	self->source_cell_ids = sp_strv_new();
	self->supporting_source_ids = sp_strv_new();
	self->warnings = sp_strv_new();

	return self;
}

/**
 * @brief Whether the word is known at all.
 *
 * @param self  Association.
 * @return true unless the source is UNKNOWN.
 */

bool standard_word_association_resolved(const struct standard_word_association *self)
{
	return self->association_source != ASSOCIATION_SOURCE_UNKNOWN;
}

/**
 * @brief Whether the word comes from the document's own numbering or labelling.
 *
 * @param self  Association.
 * @return true for an explicit word index or word label.
 */

bool standard_word_association_explicit(const struct standard_word_association *self)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(standard_word_association_explicit_sources); i++)
		if (self->association_source == standard_word_association_explicit_sources[i])
			return true;

	return false;
}

/**
 * @brief Gives what two fields must share to be able to overlap at all.
 *
 * @param self  Association.
 * @return A list of two items: the word index (int or None) and the word label
 *         (str or None).
 */

sp_val *standard_word_association_key(const struct standard_word_association *self)
{
	return spv_list_of(2, spv_copy(self->word_index),
			   self->word_label ? spv_str(self->word_label) : NULL);
}

/**
 * @brief Serializes an association.
 *
 * @param self  Association.
 * @return A dict with one key per field, the source as its name, lists as lists.
 */

sp_val *standard_word_association_to_val(const struct standard_word_association *self)
{
	sp_val *value = spv_dict();

	spv_set(value, "word_index", spv_copy(self->word_index));
	spv_set(value, "word_label", self->word_label ? spv_str(self->word_label) : NULL);
	spv_set_str(value, "association_source",
		    association_source_str(self->association_source));
	spv_set(value, "source_cell_ids", spv_from_strv(self->source_cell_ids));
	spv_set(value, "supporting_source_ids", spv_from_strv(self->supporting_source_ids));
	spv_set(value, "warnings", spv_from_strv(self->warnings));

	return value;
}

/**
 * @brief Gives the association of a cell whose word nothing establishes.
 *
 * @return A shared association with no index, no label and the UNKNOWN source; it
 *         must not be modified.
 */

const struct standard_word_association *standard_word_association_unresolved(void)
{
	static struct standard_word_association *unresolved;

	if (!unresolved)
		unresolved = standard_word_association_new();

	return unresolved;
}

/* -------------------------------------------------------------------------- */
/* payload access                                                             */
/* -------------------------------------------------------------------------- */

/**
 * @brief Reads a required key of a dict, raising KeyError when it is absent.
 *
 * Does nothing when an error is already pending, so a run of lookups reports
 * the first missing key and is checked once with sp_err().
 *
 * @param item  The dict.
 * @param key   The key.
 * @return The value; NULL when absent, null, or an error is pending.
 * @exception KeyError when the key is absent.
 */

static sp_val *req(const sp_val *item, const char *key)
{
	if (sp_err())
		return NULL;

	if (!spv_has(item, key)) {
		sp_raise(&KeyError, "%s", sp_repr(key));

		return NULL;
	}

	return spv_get(item, key);
}

/**
 * @brief Counts the items of a value iterated as a sequence.
 *
 * @param v  Value; anything but a list reads as empty.
 * @return The number of items.
 */

static size_t seq_len(const sp_val *v)
{
	return spv_is_list(v) ? spv_len(v) : 0;
}

/**
 * @brief Converts a payload value to an integer the way int() does.
 *
 * @param v  Value: a number or a decimal string.
 * @return The integer; 0 with a pending error on failure, or when one is pending.
 * @exception ValueError when a string is not a decimal integer.
 * @exception TypeError when the value is neither a number nor a string.
 */

static int64_t int_of(const sp_val *v)
{
	int64_t out = 0;

	if (sp_err())
		return 0;

	if (spv_is_bool(v) || spv_is_int(v) || spv_is_float(v))
		return spv_as_int(v, 0);

	if (spv_is_str(v)) {
		if (sp_parse_int(sp_strip(spv_as_str(v)), &out))
			return out;

		sp_raise(&ValueError, "invalid literal for int() with base 10: %s",
			 sp_repr(spv_as_str(v)));

		return 0;
	}

	sp_raise(&TypeError, "int() argument must be a string, a bytes-like object or a "
		 "real number, not '%s'", spv_is_none(v) ? "NoneType" : "object");

	return 0;
}

/**
 * @brief Converts a payload value to a float the way float() does.
 *
 * @param v  Value: a number or a numeric string.
 * @return The number; 0 with a pending error on failure, or when one is pending.
 * @exception ValueError when a string is not a number.
 * @exception TypeError when the value is neither a number nor a string.
 */

static double float_of(const sp_val *v)
{
	double out = 0;

	if (sp_err())
		return 0;

	if (spv_is_bool(v) || spv_is_int(v) || spv_is_float(v))
		return spv_as_float(v, 0);

	if (spv_is_str(v)) {
		if (sp_parse_float(sp_strip(spv_as_str(v)), &out))
			return out;

		sp_raise(&ValueError, "could not convert string to float: %s",
			 sp_repr(spv_as_str(v)));

		return 0;
	}

	sp_raise(&TypeError, "float() argument must be a string or a real number, not '%s'",
		 spv_is_none(v) ? "NoneType" : "object");

	return 0;
}

/**
 * @brief Reads four coordinates out of a bounding-box list.
 *
 * @param bbox  List of numbers.
 * @param out   Receives x0, y0, x1, y1.
 * @return true on success; false with a pending error.
 * @exception IndexError when the list holds fewer than four numbers.
 */

static bool coords_of(const sp_val *bbox, double out[4])
{
	size_t i, n = seq_len(bbox);

	if (sp_err())
		return false;

	for (i = 0; i < n; i++) {
		double value = float_of(spv_at(bbox, (int64_t)i));

		if (i < 4)
			out[i] = value;
	}

	if (sp_err())
		return false;

	if (n < 4) {
		sp_raise(&IndexError, "tuple index out of range");

		return false;
	}

	return true;
}

/**
 * @brief Reads the bounding box of a cell.
 *
 * @param cell  Cell dict with a "bbox".
 * @param out   Receives x0, y0, x1, y1.
 * @return true on success; false with a pending error.
 * @exception KeyError when the cell has no "bbox".
 */

static bool box_of(const sp_val *cell, double out[4])
{
	sp_val *bbox = req(cell, "bbox");

	if (sp_err())
		return false;

	return coords_of(bbox, out);
}

/**
 * @brief Gives a cell's text, stripped.
 *
 * @param cell  Cell dict.
 * @return The text; "" when the cell has none.
 */

static char *text_of(const sp_val *cell)
{
	if (!spv_has(cell, "text"))
		return (char*)"";

	return sp_strip(spv_to_str(spv_get(cell, "text")));
}

/**
 * @brief Gives a cell's identifier as text.
 *
 * @param cell  Cell dict.
 * @return The identifier; NULL with KeyError pending when it has none.
 * @exception KeyError when the cell has no "cell_id".
 */

static char *cell_id_of(const sp_val *cell)
{
	sp_val *id = req(cell, "cell_id");

	if (sp_err())
		return NULL;

	return spv_to_str(id);
}

/**
 * @brief Gives the vertical middle of a box.
 *
 * @param box  x0, y0, x1, y1.
 * @return The centre line.
 */

static double centre_of(const double box[4])
{
	return (box[1] + box[3]) / 2;
}

/**
 * @brief Gives the values of an optional list key as text.
 *
 * @param item  Dict.
 * @param key   Key; an absent key reads as empty.
 * @return Each value converted to text, in order.
 */

static struct sp_strv *strs_of(const sp_val *item, const char *key)
{
	struct sp_strv *out = sp_strv_new();
	sp_val *list = spv_get(item, key);
	size_t i;

	for (i = 0; i < seq_len(list); i++)
		sp_strv_push(out, spv_to_str(spv_at(list, (int64_t)i)));

	return out;
}

/**
 * @brief Lists every cell of every row of a table, in reading order.
 *
 * @param table  Table payload with its "rows" and their "cells".
 * @return A list of cell dicts; NULL with KeyError pending on failure.
 * @exception KeyError when the table or a row lacks its key.
 */

static sp_val *all_cells(const sp_val *table)
{
	sp_val *rows = req(table, "rows"), *found = spv_list();
	size_t r, c;

	if (sp_err())
		return NULL;

	for (r = 0; r < seq_len(rows); r++) {
		sp_val *cells = req(spv_at(rows, (int64_t)r), "cells");

		if (sp_err())
			return NULL;

		for (c = 0; c < seq_len(cells); c++)
			spv_append(found, spv_at(cells, (int64_t)c));
	}

	return found;
}

/** @brief An item carried with the keys it is sorted on. */

struct keyed {
	double a;
	double b;
	sp_val *item;
};

/**
 * @brief Orders keyed items on their first key, then their second.
 *
 * @param x    First struct keyed *.
 * @param y    Second struct keyed *.
 * @param ctx  Unused.
 * @return Negative, zero or positive as the first sorts before, with or after.
 */

static int keyed_cmp(const void *x, const void *y, void *ctx)
{
	const struct keyed *l = static_cast<const struct keyed*>(x), *r = static_cast<const struct keyed*>(y);

	(void)ctx;

	if (l->a != r->a)
		return l->a < r->a ? -1 : 1;

	if (l->b != r->b)
		return l->b < r->b ? -1 : 1;

	return 0;
}

/**
 * @brief Sorts keyed items stably and gives the items back as a list.
 *
 * @param keyed  Vector of struct keyed *.
 * @return The items, in key order.
 */

static sp_val *sorted_items(struct sp_vec *keyed)
{
	sp_val *out = spv_list();
	size_t i;

	sp_vec_sort(keyed, keyed_cmp, NULL);

	for (i = 0; i < keyed->len; i++)
		spv_append(out, SP_VEC_AT(struct keyed, keyed, i)->item);

	return out;
}

/**
 * @brief Adds an item to a sort with its two keys.
 *
 * @param keyed  Vector of struct keyed *.
 * @param a      First key.
 * @param b      Second key.
 * @param item   Item.
 */

static void push_keyed(struct sp_vec *keyed, double a, double b, sp_val *item)
{
	struct keyed *entry = SP_NEW(struct keyed);

	entry->a = a;
	entry->b = b;
	entry->item = item;
	sp_vec_push(keyed, entry);
}

/**
 * @brief Sorts cells by row index, then column index.
 *
 * @param cells  List of cell dicts.
 * @return The cells in that order; NULL with a pending error on failure.
 * @exception KeyError when a cell lacks "row_index" or "column_index".
 */

static sp_val *sorted_by_position(const sp_val *cells)
{
	struct sp_vec *keyed = sp_vec_new();
	size_t i;

	for (i = 0; i < seq_len(cells); i++) {
		sp_val *cell = spv_at(cells, (int64_t)i);
		double row = (double)int_of(req(cell, "row_index"));
		double column = (double)int_of(req(cell, "column_index"));

		if (sp_err())
			return NULL;

		push_keyed(keyed, row, column, cell);
	}

	return sorted_items(keyed);
}

/* -------------------------------------------------------------------------- */
/* reading the word column                                                    */
/* -------------------------------------------------------------------------- */

/**
 * @brief Whether a text is a size rather than an identity: the number comes before the noun.
 *
 * @param text  Cell text.
 * @return true for texts such as "2 Words".
 */

bool standard_word_association_is_word_count(const char *text)
{
	return sp_re_search_p("\\b\\d+\\s+words?\\b", SP_RE_I, text) != NULL;
}

/**
 * @brief Finds the bare "Word" heading of a word column, if the diagram has one.
 *
 * @param table  Table payload (dict) with its "rows" and their "cells".
 * @return The heading cell (a dict of the table), leftmost then topmost; NULL when
 *         there is none. NULL is also the error return: test sp_err().
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

sp_val *standard_word_association_word_heading(const sp_val *table)
{
	sp_val *cells = all_cells(table), *best = NULL;
	double best_box[4] = { 0, 0, 0, 0 };
	size_t i;

	if (!cells)
		return NULL;

	for (i = 0; i < spv_len(cells); i++) {
		sp_val *cell = spv_at(cells, (int64_t)i);
		double box[4];

		if (!sp_re_match_p(WORD_HEADING, SP_RE_I, text_of(cell)))
			continue;

		if (!box_of(cell, box))
			return NULL;

		if (!best || box[0] < best_box[0] ||
		    (box[0] == best_box[0] && box[1] < best_box[1])) {
			best = cell;
			memcpy(best_box, box, sizeof(box));
		}
	}

	return best;
}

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

sp_val *standard_word_association_word_index_cells(const sp_val *table, sp_val **heading_out)
{
	sp_val *heading = standard_word_association_word_heading(table);
	sp_val *found = spv_list(), *cells;
	double head_box[4];
	size_t i;

	if (heading_out)
		*heading_out = NULL;

	if (sp_err())
		return NULL;

	if (!heading)
		return found;

	if (!box_of(heading, head_box))
		return NULL;

	cells = all_cells(table);

	if (!cells)
		return NULL;

	for (i = 0; i < spv_len(cells); i++) {
		sp_val *cell = spv_at(cells, (int64_t)i);
		char *text = text_of(cell);
		struct sp_strv *tokens;
		double box[4];
		bool small = true;
		size_t t;

		if (cell == heading || sp_empty(text))
			continue;

		if (!box_of(cell, box))
			return NULL;

		if (!(box[0] >= head_box[0] - 1 && box[2] <= head_box[2] + 1 &&
		      sp_re_match_p(WORD_TOKENS, 0, text)))
			continue;

		tokens = sp_split(text, NULL);

		for (t = 0; t < tokens->len && small; t++)
			small = sp_to_int(tokens->items[t]) <= MAX_WORD_INDEX;

		if (small)
			spv_append(found, cell);
	}

	if (heading_out)
		*heading_out = heading;

	return found;
}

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
		const struct standard_word_association_band *band)
{
	struct sp_strv *tokens;
	int64_t previous = 0, step = 0;
	double top, bottom;
	size_t i;

	if (!box || !band)
		return false;

	tokens = sp_split(text ? text : "", NULL);

	/*
	 * The column pass can gather the word column's own heading together with
	 * the ruler beside it. Dropping the heading leaves the same ruler run.
	 */

	if (tokens->len && sp_re_match_p(WORD_HEADING, SP_RE_I, tokens->items[0]))
		tokens = sp_strv_slice(tokens, 1, SP_END);

	if (tokens->len < MIN_RULER_RUN)
		return false;

	for (i = 0; i < tokens->len; i++)
		if (!sp_isdigit(tokens->items[i]))
			return false;

	for (i = 0; i < tokens->len; i++)
		if (sp_to_int(tokens->items[i]) > STANDARD_STATED_RANGE_MAX_BIT)
			return false;

	for (i = 0; i < tokens->len; i++) {
		int64_t value = sp_to_int(tokens->items[i]);

		if (i == 1)
			step = value - previous;

		if (i > 0 && (value - previous != step || (step != 1 && step != -1)))
			return false;

		previous = value;
	}

	top = spv_as_float(spv_at(box, 1), 0);
	bottom = spv_as_float(spv_at(box, 3), 0);

	return !(bottom <= band->top || top >= band->bottom);
}

/**
 * @brief Splits cells into printed lines.
 *
 * @param cells   List of cell dicts.
 * @param groups  Receives a vector of lists of cells, one per line, top first.
 * @return 1 with the lines; 0 when any cell covers several lines; -1 with a
 *         pending error.
 * @exception KeyError when a cell has no "bbox".
 */

static int lines_of(const sp_val *cells, struct sp_vec **groups)
{
	size_t n = seq_len(cells), i;
	double *heights, *sorted, usual, last_centre = 0;
	struct sp_vec *keyed = sp_vec_new();
	sp_val *ordered, *group = NULL;

	*groups = sp_vec_new();

	if (n == 0)
		return 1;

	heights = static_cast<double*>(sp_alloc_atomic(sizeof(double) * n));
	sorted = static_cast<double*>(sp_alloc_atomic(sizeof(double) * n));

	for (i = 0; i < n; i++) {
		sp_val *cell = spv_at(cells, (int64_t)i);
		double box[4];

		if (!box_of(cell, box))
			return -1;

		heights[i] = box[3] - box[1];
		push_keyed(keyed, centre_of(box), box[0], cell);
	}

	memcpy(sorted, heights, sizeof(double) * n);

	for (i = 1; i < n; i++) {
		double value = sorted[i];
		size_t j;

		for (j = i; j > 0 && sorted[j - 1] > value; j--)
			sorted[j] = sorted[j - 1];

		sorted[j] = value;
	}

	usual = n % 2 ? sorted[n / 2] : (sorted[n / 2 - 1] + sorted[n / 2]) / 2;

	if (usual <= 0)
		return 0;

	/* A wrapped label belongs to lines the split cannot tell apart. */

	for (i = 0; i < n; i++)
		if (heights[i] > usual * MULTI_LINE_HEIGHT)
			return 0;

	sp_vec_sort(keyed, keyed_cmp, NULL);
	ordered = sorted_items(keyed);

	for (i = 0; i < n; i++) {
		double centre = SP_VEC_AT(struct keyed, keyed, i)->a;

		if (!group || centre - last_centre > usual / 2) {
			group = spv_list();
			sp_vec_push(*groups, group);
		}

		spv_append(group, spv_at(ordered, (int64_t)i));
		last_centre = centre;
	}

	return 1;
}

/**
 * @brief Lists every word number in the row's word cells, in reading order.
 *
 * @param cells   List of word cells.
 * @param tokens  Receives the word numbers.
 * @return true on success; false with a pending error.
 * @exception KeyError when a cell has no "bbox".
 */

static bool word_tokens(const sp_val *cells, sp_val **tokens)
{
	struct sp_vec *keyed = sp_vec_new();
	sp_val *ordered;
	size_t i, t;

	*tokens = spv_list();

	for (i = 0; i < seq_len(cells); i++) {
		sp_val *cell = spv_at(cells, (int64_t)i);
		double box[4];

		if (!box_of(cell, box))
			return false;

		push_keyed(keyed, box[1], box[0], cell);
	}

	ordered = sorted_items(keyed);

	for (i = 0; i < spv_len(ordered); i++) {
		struct sp_strv *parts = sp_split(text_of(spv_at(ordered, (int64_t)i)), NULL);

		for (t = 0; t < parts->len; t++) {
			int64_t value;

			if (!sp_parse_int(parts->items[t], &value)) {
				sp_raise(&ValueError, "invalid literal for int() with base 10: %s",
					 sp_repr(parts->items[t]));

				return false;
			}

			spv_append(*tokens, spv_int(value));
		}
	}

	return true;
}

/**
 * @brief Gives the identifiers and the cited sources of a set of cells, each once.
 *
 * @param cells    List of cell dicts.
 * @param ids      Receives the cell identifiers.
 * @param sources  Receives the source identifiers.
 * @return true on success; false with KeyError pending.
 * @exception KeyError when a cell has no "cell_id".
 */

static bool sources_of(const sp_val *cells, struct sp_strv **ids, struct sp_strv **sources)
{
	struct sp_strv *all_ids = sp_strv_new(), *all_sources = sp_strv_new();
	size_t i;

	for (i = 0; i < seq_len(cells); i++) {
		char *id = cell_id_of(spv_at(cells, (int64_t)i));

		if (!id)
			return false;

		sp_strv_push(all_ids, id);
	}

	for (i = 0; i < seq_len(cells); i++)
		sp_strv_extend(all_sources, strs_of(spv_at(cells, (int64_t)i), "source_ids"));

	*ids = sp_strv_unique(all_ids);
	*sources = sp_strv_unique(all_sources);

	return true;
}

/**
 * @brief Builds an association.
 *
 * @param word_index  Int value or NULL.
 * @param word_label  Label or NULL.
 * @param source      Where the word came from.
 * @param ids         Word cells that carry the evidence; NULL for none.
 * @param sources     Sources they cite; NULL for none.
 * @param warning     One warning, or NULL for none.
 * @return The association.
 */

static struct standard_word_association *association_of(sp_val *word_index,
		const char *word_label, enum association_source source, struct sp_strv *ids,
		struct sp_strv *sources, const char *warning)
{
	struct standard_word_association *self = standard_word_association_new();

	self->word_index = word_index;
	self->word_label = word_label;
	self->association_source = source;

	if (ids)
		self->source_cell_ids = ids;

	if (sources)
		self->supporting_source_ids = sources;

	if (warning)
		sp_strv_push(self->warnings, warning);

	return self;
}

/**
 * @brief Gives the same association to every cell of a list.
 *
 * @param associations  Map of cell id to association.
 * @param cells         List of cell dicts.
 * @param association   Association to give.
 * @return true on success; false with KeyError pending.
 * @exception KeyError when a cell has no "cell_id".
 */

static bool assign_all(struct sp_map *associations, const sp_val *cells,
		struct standard_word_association *association)
{
	size_t i;

	for (i = 0; i < seq_len(cells); i++) {
		char *id = cell_id_of(spv_at(cells, (int64_t)i));

		if (!id)
			return false;

		sp_map_set(associations, id, association);
	}

	return true;
}

/**
 * @brief Removes the first item equal to a value from a list.
 *
 * @param list  List.
 * @param item  Value to remove.
 */

static void list_remove(sp_val *list, const sp_val *item)
{
	size_t i;

	for (i = 0; i < spv_len(list); i++) {
		if (spv_eq(spv_at(list, (int64_t)i), item)) {
			spv_pop(list, (int64_t)i);

			return;
		}
	}
}

/**
 * @brief Gives every cell of a bitfield table the word it belongs to.
 *
 * @param table  Table payload (dict) with its "rows" and their "cells".
 * @return Map of cell id to struct standard_word_association *; NULL with a pending
 *         error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

struct sp_map *standard_word_association_associate_words(const sp_val *table)
{
	struct sp_map *associations = sp_map_new();
	struct sp_set *marked = sp_set_new();
	sp_val *heading, *index_cells, *rows;
	size_t i, r;

	index_cells = standard_word_association_word_index_cells(table, &heading);

	if (!index_cells)
		return NULL;

	for (i = 0; i < spv_len(index_cells); i++) {
		char *id = cell_id_of(spv_at(index_cells, (int64_t)i));

		if (!id)
			return NULL;

		sp_set_add(marked, id);
	}

	if (heading) {
		char *id = cell_id_of(heading);

		if (!id)
			return NULL;

		sp_set_add(marked, id);
	}

	rows = req(table, "rows");

	if (sp_err())
		return NULL;

	for (r = 0; r < seq_len(rows); r++) {
		sp_val *row = spv_at(rows, (int64_t)r);
		sp_val *cells = req(row, "cells");
		sp_val *members = spv_list(), *word_cells = spv_list(), *others = spv_list();
		sp_val *inline_index = NULL, *tokens, *snapshot;
		const char *inline_label = NULL;
		struct sp_strv *ids, *sources;
		struct sp_vec *groups;
		int split;
		size_t c;

		if (sp_err())
			return NULL;

		for (c = 0; c < seq_len(cells); c++)
			if (!sp_empty(text_of(spv_at(cells, (int64_t)c))))
				spv_append(members, spv_at(cells, (int64_t)c));

		for (c = 0; c < spv_len(members); c++) {
			sp_val *cell = spv_at(members, (int64_t)c);
			char *id = cell_id_of(cell);

			if (!id)
				return NULL;

			if (sp_set_has(marked, id) && sp_re_match_p(WORD_TOKENS, 0, text_of(cell)))
				spv_append(word_cells, cell);

			if (!sp_set_has(marked, id))
				spv_append(others, cell);
		}

		/* A marker naming its own word speaks for the whole row. */

		snapshot = spv_copy(others);

		for (c = 0; c < spv_len(snapshot); c++) {
			sp_val *cell = spv_at(snapshot, (int64_t)c);
			char *text = text_of(cell);
			struct sp_match *match = sp_re_match_p(INLINE_WORD_INDEX, SP_RE_I, text);

			if (match) {
				inline_index = spv_int(sp_to_int(sp_match_group(match, 1)));
				list_remove(others, cell);

				if (spv_len(word_cells) == 0)
					spv_append(word_cells, cell);

				break;
			}

			match = sp_re_match_p(INLINE_WORD_LABEL, SP_RE_I, text);

			if (match && !standard_word_association_is_word_count(text)) {
				inline_label = sp_strdup(sp_match_group(match, 1));
				list_remove(others, cell);

				if (spv_len(word_cells) == 0)
					spv_append(word_cells, cell);

				break;
			}
		}

		if (!sources_of(word_cells, &ids, &sources))
			return NULL;

		if (inline_label) {
			if (!assign_all(associations, others,
					association_of(NULL, inline_label,
						       ASSOCIATION_SOURCE_EXPLICIT_WORD_LABEL,
						       ids, sources, NULL)))
				return NULL;

			continue;
		}

		if (inline_index) {
			tokens = spv_list_of(1, inline_index);
		} else if (!word_tokens(word_cells, &tokens)) {
			return NULL;
		}

		if (spv_len(tokens) == 0) {
			const char *warning = spv_len(index_cells) ?
				STANDARD_WORD_ASSOCIATION_NO_WORD_INDEX_IN_ROW : NULL;

			for (c = 0; c < spv_len(others); c++) {
				sp_val *cell = spv_at(others, (int64_t)c);
				int64_t row_index = int_of(req(row, "row_index"));
				char *id = cell_id_of(cell);

				if (!id || sp_err())
					return NULL;

				sp_map_set(associations, id,
					   association_of(spv_int(row_index), NULL,
							  ASSOCIATION_SOURCE_GEOMETRIC_ROW, NULL,
							  NULL, warning));
			}

			continue;
		}

		if (spv_len(tokens) == 1) {
			if (!assign_all(associations, others,
					association_of(spv_at(tokens, 0), NULL,
						       ASSOCIATION_SOURCE_EXPLICIT_WORD_INDEX,
						       ids, sources, NULL)))
				return NULL;

			continue;
		}

		/*
		 * Several words share one band. Their lines are still distinct on
		 * the page, so match line to word number in reading order, and only
		 * if there are exactly as many lines as the document named words.
		 */

		split = lines_of(others, &groups);

		if (split < 0)
			return NULL;

		if (split == 0 || groups->len != spv_len(tokens)) {
			const char *reason = split == 0 ?
				STANDARD_WORD_ASSOCIATION_WORD_LINES_NOT_SEPARABLE :
				STANDARD_WORD_ASSOCIATION_WORD_LINE_COUNT_MISMATCH;

			for (c = 0; c < spv_len(others); c++) {
				char *id = cell_id_of(spv_at(others, (int64_t)c));

				if (!id)
					return NULL;

				sp_map_set(associations, id,
					   association_of(NULL, NULL, ASSOCIATION_SOURCE_UNKNOWN,
							  ids, sources, reason));
			}

			continue;
		}

		for (c = 0; c < groups->len; c++)
			if (!assign_all(associations, static_cast<const sp_val*>(groups->items[c]),
					association_of(spv_at(tokens, (int64_t)c), NULL,
						       ASSOCIATION_SOURCE_EXPLICIT_WORD_INDEX,
						       ids, sources, NULL)))
				return NULL;
	}

	return associations;
}

/* -------------------------------------------------------------------------- */
/* keeping a ruler line out of a field's name                                 */
/* -------------------------------------------------------------------------- */

/**
 * @brief Reads a page number leniently, as int() would on a stored value.
 *
 * @param v     Stored value.
 * @param dflt  Value when it cannot be read.
 * @return The integer.
 */

static int64_t loose_int(const sp_val *v, int64_t dflt)
{
	int64_t out;

	if (spv_is_str(v))
		return sp_parse_int(sp_strip(spv_as_str(v)), &out) ? out : dflt;

	return spv_as_int(v, dflt);
}

/**
 * @brief Lists every word box the extractor found on one page, in no particular order.
 *
 * @param layout  Layout payload (dict) with its "pages"; NULL when there is none.
 * @param page    Page number.
 * @return A list of word dicts, empty when the layout or the page is missing.
 */

sp_val *standard_word_association_page_words(const sp_val *layout, int64_t page)
{
	sp_val *pages, *found = spv_list();
	size_t p, b, l, w;

	if (!spv_truthy(layout))
		return found;

	pages = spv_get(layout, "pages");

	for (p = 0; p < seq_len(pages); p++) {
		sp_val *entry = spv_at(pages, (int64_t)p);
		sp_val *blocks;

		if (loose_int(spv_has(entry, "page") ? spv_get(entry, "page") : spv_int(-1), -1)
		    != page)
			continue;

		blocks = spv_get(entry, "blocks");

		for (b = 0; b < seq_len(blocks); b++) {
			sp_val *lines = spv_get(spv_at(blocks, (int64_t)b), "lines");

			for (l = 0; l < seq_len(lines); l++) {
				sp_val *words = spv_get(spv_at(lines, (int64_t)l), "words");

				for (w = 0; w < seq_len(words); w++)
					spv_append(found, spv_at(words, (int64_t)w));
			}
		}

		return found;
	}

	return found;
}

/**
 * @brief Finds the vertical strip the visible ruler is printed in, from the labels themselves.
 *
 * @param bit_labels  List of bit-label dicts, each with a "bbox"; NULL reads as empty.
 * @return The strip; NULL when there are no labels. NULL is also the error return:
 *         test sp_err().
 * @exception KeyError when a label has no "bbox".
 */

struct standard_word_association_band *standard_word_association_ruler_band(
		const sp_val *bit_labels)
{
	struct standard_word_association_band *band = NULL;
	size_t i;

	for (i = 0; i < seq_len(bit_labels); i++) {
		double box[4];

		if (!box_of(spv_at(bit_labels, (int64_t)i), box))
			return NULL;

		if (!band) {
			band = SP_NEW(struct standard_word_association_band);
			band->top = box[1];
			band->bottom = box[3];
			continue;
		}

		if (box[1] < band->top)
			band->top = box[1];

		if (box[3] > band->bottom)
			band->bottom = box[3];
	}

	return band;
}

/**
 * @brief Lists the page's words whose box lies inside a box, within a tolerance.
 *
 * @param words      List of word dicts with "bbox".
 * @param box        x0, y0, x1, y1 of the containing box.
 * @param tolerance  Slack allowed on every side.
 * @return A list of word dicts; NULL with a pending error.
 * @exception KeyError when a word has no "bbox".
 */

static sp_val *words_within(const sp_val *words, const double box[4], double tolerance)
{
	sp_val *found = spv_list();
	size_t i;

	for (i = 0; i < seq_len(words); i++) {
		sp_val *word = spv_at(words, (int64_t)i);
		double w[4];

		if (!box_of(word, w))
			return NULL;

		if (w[0] >= box[0] - tolerance && w[2] <= box[2] + tolerance &&
		    w[1] >= box[1] - tolerance && w[3] <= box[3] + tolerance)
			spv_append(found, word);
	}

	return found;
}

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
		const sp_val *words, const struct standard_word_association_band *band)
{
	struct sp_vec *keyed = sp_vec_new();
	struct sp_strv *parts = sp_strv_new();
	sp_val *inside, *ordered;
	double cell_box[4];
	size_t i, dropped = 0;
	char *rebuilt;

	(void)text;

	if (!band || seq_len(words) == 0)
		return NULL;

	if (!coords_of(box, cell_box))
		return NULL;

	inside = words_within(words, cell_box, 0.5);

	if (!inside || spv_len(inside) < 2)
		return NULL;

	for (i = 0; i < spv_len(inside); i++) {
		sp_val *word = spv_at(inside, (int64_t)i);
		double w[4];

		box_of(word, w);

		/*
		 * An overlap with the ruler's strip is the evidence; nothing about
		 * the word's own text is consulted, so a numeric field name is safe.
		 */

		if (!(w[3] <= band->top || w[1] >= band->bottom))
			dropped++;
		else
			push_keyed(keyed, w[1], w[0], word);
	}

	if (dropped == 0 || keyed->len == 0)
		return NULL;

	ordered = sorted_items(keyed);

	for (i = 0; i < spv_len(ordered); i++) {
		sp_val *value = req(spv_at(ordered, (int64_t)i), "text");

		if (sp_err())
			return NULL;

		sp_strv_push(parts, spv_to_str(value));
	}

	rebuilt = sp_strip(sp_re_sub_p("\\s+", 0, " ", sp_join(" ", parts), 0));

	return sp_empty(rebuilt) ? NULL : rebuilt;
}

/* -------------------------------------------------------------------------- */
/* which cells can name a field                                               */
/* -------------------------------------------------------------------------- */

/**
 * @brief Creates an empty field candidate.
 *
 * @return A zeroed candidate with empty lists.
 */

struct field_candidate *field_candidate_new(void)
{
	struct field_candidate *self = SP_NEW(struct field_candidate);

	self->cell_id = "";
	self->text = "";
	self->covered_labels = spv_list();
	self->source_ids = sp_strv_new();
	self->provenance = "";
	self->warnings = sp_strv_new();

	return self;
}

/**
 * @brief Finds the table cell a measured span was taken from.
 *
 * @param table  Table payload.
 * @param span   Span dict with "row_index", "bbox" and "text".
 * @return The cell; NULL when there is none. NULL is also the error return:
 *         test sp_err().
 * @exception KeyError when the table, a row, a cell or the span lacks a key.
 */

static sp_val *span_cell(const sp_val *table, const sp_val *span)
{
	sp_val *rows = req(table, "rows");
	size_t r, c;

	if (sp_err())
		return NULL;

	for (r = 0; r < seq_len(rows); r++) {
		sp_val *row = spv_at(rows, (int64_t)r);
		sp_val *cells;

		if (int_of(req(row, "row_index")) != int_of(req(span, "row_index")))
			continue;

		if (sp_err())
			return NULL;

		cells = req(row, "cells");

		if (sp_err())
			return NULL;

		for (c = 0; c < seq_len(cells); c++) {
			sp_val *cell = spv_at(cells, (int64_t)c);
			sp_val *cell_box = req(cell, "bbox"), *span_box = req(span, "bbox");

			if (sp_err())
				return NULL;

			if (!spv_eq(cell_box, span_box))
				continue;

			if (sp_streq(text_of(cell), sp_strip(spv_to_str(req(span, "text")))) &&
			    !sp_err())
				return cell;

			if (sp_err())
				return NULL;
		}
	}

	return NULL;
}

/**
 * @brief Finds a cell of the table by its identifier.
 *
 * Kept for callers that hold only an identifier.
 *
 * @param table    Table payload.
 * @param cell_id  Identifier looked for.
 * @return The cell; NULL when there is none. NULL is also the error return:
 *         test sp_err().
 * @exception KeyError when the table, a row or a cell lacks a key.
 */

static __attribute__((unused)) sp_val *cell_of(const sp_val *table, const char *cell_id)
{
	sp_val *cells = all_cells(table);
	size_t i;

	if (!cells)
		return NULL;

	for (i = 0; i < spv_len(cells); i++) {
		char *id = cell_id_of(spv_at(cells, (int64_t)i));

		if (!id)
			return NULL;

		if (sp_streq(id, cell_id))
			return spv_at(cells, (int64_t)i);
	}

	return NULL;
}

/**
 * @brief Whether a label states at least one positional range of its own.
 *
 * @param value    Label text.
 * @param cell     Cell the label belongs to.
 * @param context  What the surroundings say about bits.
 * @return true when one range is positional; false with a pending error on failure.
 * @exception KeyError when the cell lacks "cell_id" or "provenance".
 */

static bool states_position(const char *value, const sp_val *cell,
		const struct range_context *context)
{
	char *id = cell_id_of(cell);
	sp_val *provenance = req(cell, "provenance");
	struct sp_vec *stated;
	size_t i;

	if (!id || sp_err())
		return false;

	stated = standard_stated_range_stated_ranges_for_cell(value, id,
			strs_of(cell, "source_ids"), spv_to_str(provenance), context, NULL);

	for (i = 0; i < stated->len; i++)
		if (standard_stated_bit_range_positional(static_cast<const struct standard_stated_bit_range*>(stated->items[i])))
			return true;

	return false;
}

/**
 * @brief Gives a stated field's label, cut back to its own printed line if need be.
 *
 * Only a label that states its own bits is touched, and only when dropping
 * the ruler's line leaves the stated range intact. A measured span keeps the
 * text it always had.
 *
 * @param text     Label text.
 * @param cell     Cell of the label; NULL when the span matched none.
 * @param context  What the surroundings say about bits.
 * @param band     The ruler's strip, or NULL.
 * @param words    Word dicts of the page.
 * @param cleaned  Receives whether the label was cut back.
 * @return The label; NULL with a pending error on failure.
 * @exception KeyError when the cell or a word lacks a required key.
 */

static const char *stated_label(const char *text, const sp_val *cell,
		const struct range_context *context,
		const struct standard_word_association_band *band, const sp_val *words,
		bool *cleaned)
{
	char *rebuilt;
	sp_val *box;

	*cleaned = false;

	if (!cell)
		return text;

	if (!states_position(text, cell, context))
		return sp_err() ? NULL : text;

	box = req(cell, "bbox");

	if (sp_err())
		return NULL;

	rebuilt = standard_word_association_isolate_from_ruler_line(text, box, words, band);

	if (sp_err())
		return NULL;

	if (!rebuilt || sp_streq(rebuilt, text))
		return text;

	if (!states_position(rebuilt, cell, context))
		return sp_err() ? NULL : text;

	*cleaned = true;

	return rebuilt;
}

/**
 * @brief Gives the identifiers of the word column's heading and number cells.
 *
 * @param table  Table payload.
 * @return The reserved cell ids; NULL with a pending error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

static struct sp_set *reserved_cells(const sp_val *table)
{
	struct sp_set *reserved = sp_set_new();
	sp_val *heading, *index_cells;
	size_t i;

	index_cells = standard_word_association_word_index_cells(table, &heading);

	if (!index_cells)
		return NULL;

	for (i = 0; i < spv_len(index_cells); i++) {
		char *id = cell_id_of(spv_at(index_cells, (int64_t)i));

		if (!id)
			return NULL;

		sp_set_add(reserved, id);
	}

	if (heading) {
		char *id = cell_id_of(heading);

		if (!id)
			return NULL;

		sp_set_add(reserved, id);
	}

	return reserved;
}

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
		const sp_val *table, const sp_val *words)
{
	struct sp_vec *candidates;
	struct sp_set *chosen = sp_set_new(), *reserved;
	struct standard_word_association_band *band;
	sp_val *cells, *found = spv_list();
	size_t i;

	candidates = standard_word_association_field_candidates(bitfield, table, words, NULL,
								 NULL);

	if (!candidates)
		return NULL;

	for (i = 0; i < candidates->len; i++)
		sp_set_add(chosen, SP_VEC_AT(struct field_candidate, candidates, i)->cell_id);

	reserved = reserved_cells(table);

	if (!reserved)
		return NULL;

	band = standard_word_association_ruler_band(spv_get(bitfield, "bit_labels"));

	if (sp_err())
		return NULL;

	cells = all_cells(table);

	if (!cells)
		return NULL;

	for (i = 0; i < spv_len(cells); i++) {
		sp_val *cell = spv_at(cells, (int64_t)i);
		char *id = cell_id_of(cell);
		char *text = text_of(cell);
		sp_val *box;

		if (!id)
			return NULL;

		if (sp_set_has(chosen, id) || sp_set_has(reserved, id) ||
		    !spv_truthy(spv_get(cell, "semantic")) || sp_empty(text) ||
		    sp_re_match_p(RULER_LABEL, 0, text))
			continue;

		box = req(cell, "bbox");

		if (sp_err())
			return NULL;

		if (standard_word_association_is_pure_numeric_ruler_cell(text, box, band) ||
		    !spv_truthy(spv_get(cell, "source_ids")))
			continue;

		spv_append(found, cell);
	}

	return sorted_by_position(found);
}

/**
 * @brief Builds a candidate for a cell appended after the measured spans.
 *
 * @param index  Position of the candidate in the list.
 * @param cell   Cell dict.
 * @param text   Label to record.
 * @return The candidate; NULL with a pending error on failure.
 * @exception KeyError when the cell lacks a required key.
 */

static struct field_candidate *cell_candidate(size_t index, const sp_val *cell,
		const char *text)
{
	struct field_candidate *candidate = field_candidate_new();
	sp_val *provenance;

	candidate->index = (int64_t)index;
	candidate->cell_id = cell_id_of(cell);
	candidate->text = text;
	candidate->row_index = int_of(req(cell, "row_index"));
	candidate->column_index = int_of(req(cell, "column_index"));
	candidate->source_ids = strs_of(cell, "source_ids");
	provenance = req(cell, "provenance");
	candidate->from_geometric_span = false;
	candidate->warnings = strs_of(cell, "warnings");

	if (sp_err())
		return NULL;

	candidate->provenance = spv_to_str(provenance);

	return candidate;
}

/**
 * @brief Lists the cells of a table named in a set, ordered by row then column.
 *
 * @param table  Table payload.
 * @param names  Cell ids wanted; NULL reads as empty.
 * @return A list of cells; NULL with a pending error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

static sp_val *named_cells(const sp_val *table, const struct sp_set *names)
{
	sp_val *cells = all_cells(table), *found = spv_list();
	size_t i;

	if (!cells)
		return NULL;

	for (i = 0; i < spv_len(cells); i++) {
		char *id = cell_id_of(spv_at(cells, (int64_t)i));

		if (!id)
			return NULL;

		if (names && sp_set_has(names, id))
			spv_append(found, spv_at(cells, (int64_t)i));
	}

	return sorted_by_position(found);
}

/**
 * @brief Appends a candidate for every listed cell not yet seen.
 *
 * @param found  Vector of struct field_candidate *.
 * @param seen   Cell ids already offered; updated when mark is true.
 * @param cells  Cells to offer, in order.
 * @param mark   Whether an appended cell counts as seen afterwards.
 * @return true on success; false with a pending error.
 * @exception KeyError when a cell lacks a required key.
 */

static bool append_named(struct sp_vec *found, struct sp_set *seen, const sp_val *cells,
		bool mark)
{
	size_t i;

	for (i = 0; i < spv_len(cells); i++) {
		sp_val *cell = spv_at(cells, (int64_t)i);
		char *id = cell_id_of(cell);
		struct field_candidate *candidate;

		if (!id)
			return false;

		if (sp_set_has(seen, id))
			continue;

		candidate = cell_candidate(found->len, cell, text_of(cell));

		if (!candidate)
			return false;

		sp_vec_push(found, candidate);

		if (mark)
			sp_set_add(seen, id);
	}

	return true;
}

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
		const struct sp_set *value_local_cells)
{
	sp_val *bit_labels = spv_get(bitfield, "bit_labels");
	sp_val *labels = spv_list(), *spans, *cells, *extra = spv_list(), *ordered;
	struct range_context *context = range_context_new();
	struct standard_word_association_band *band;
	struct sp_vec *found = sp_vec_new();
	struct sp_set *seen = sp_set_new(), *reserved;
	size_t i;

	for (i = 0; i < seq_len(bit_labels); i++) {
		int64_t value = int_of(req(spv_at(bit_labels, (int64_t)i), "value"));

		if (sp_err())
			return NULL;

		spv_append(labels, spv_int(value));
	}

	context->in_bitfield_region = true;
	context->ruler_labels = labels;
	band = standard_word_association_ruler_band(bit_labels);

	if (sp_err())
		return NULL;

	reserved = reserved_cells(table);

	if (!reserved)
		return NULL;

	spans = spv_get(bitfield, "spans");

	for (i = 0; i < seq_len(spans); i++) {
		sp_val *span = spv_at(spans, (int64_t)i);
		sp_val *cell = span_cell(table, span), *covered, *text, *provenance = NULL;
		struct field_candidate *candidate = field_candidate_new();
		const char *cell_id = "", *label;
		bool cleaned;
		size_t k;

		if (sp_err())
			return NULL;

		if (cell) {
			cell_id = cell_id_of(cell);

			if (!cell_id)
				return NULL;
		}

		text = req(span, "text");

		if (sp_err())
			return NULL;

		label = stated_label(spv_to_str(text), cell, context, band, words, &cleaned);

		if (!label)
			return NULL;

		candidate->index = (int64_t)found->len;
		candidate->cell_id = cell_id;
		candidate->text = label;
		candidate->row_index = int_of(req(span, "row_index"));
		candidate->column_index = cell ? int_of(req(cell, "column_index")) : -1;
		covered = req(span, "covered_labels");

		for (k = 0; !sp_err() && k < seq_len(covered); k++)
			spv_append(candidate->covered_labels,
				   spv_int(int_of(spv_at(covered, (int64_t)k))));

		candidate->source_ids = strs_of(span, "source_ids");

		if (cell)
			provenance = req(cell, "provenance");

		if (sp_err())
			return NULL;

		candidate->provenance = cell ? spv_to_str(provenance) : "UNRESOLVED";
		candidate->from_geometric_span = true;
		candidate->warnings = strs_of(span, "warnings");

		if (cleaned)
			sp_strv_push(candidate->warnings,
				     STANDARD_WORD_ASSOCIATION_RULER_LINE_EXCLUDED);

		sp_vec_push(found, candidate);

		if (!sp_empty(cell_id))
			sp_set_add(seen, cell_id);
	}

	cells = all_cells(table);

	if (!cells)
		return NULL;

	for (i = 0; i < spv_len(cells); i++) {
		sp_val *cell = spv_at(cells, (int64_t)i);
		char *id = cell_id_of(cell);

		if (!id)
			return NULL;

		if (sp_set_has(seen, id) || sp_set_has(reserved, id) ||
		    !spv_truthy(spv_get(cell, "semantic")))
			continue;

		/* A bare ruler label is the ruler, not a field. */

		if (sp_re_match_p(RULER_LABEL, 0, text_of(cell)))
			continue;

		if (states_position(text_of(cell), cell, context))
			spv_append(extra, cell);
		else if (sp_err())
			return NULL;
	}

	ordered = sorted_by_position(extra);

	if (!ordered)
		return NULL;

	for (i = 0; i < spv_len(ordered); i++) {
		sp_val *cell = spv_at(ordered, (int64_t)i);
		struct field_candidate *candidate;
		const char *label;
		bool cleaned;

		label = stated_label(text_of(cell), cell, context, band, words, &cleaned);

		if (!label)
			return NULL;

		candidate = cell_candidate(found->len, cell, label);

		if (!candidate)
			return NULL;

		if (cleaned)
			sp_strv_push(candidate->warnings,
				     STANDARD_WORD_ASSOCIATION_RULER_LINE_EXCLUDED);

		sp_vec_push(found, candidate);
		sp_set_add(seen, candidate->cell_id);
	}

	/*
	 * Named directly by cell id, so this never needs to ask which cells are
	 * unpositioned, which is the question that produced these two sets.
	 */

	ordered = named_cells(table, value_local_cells);

	if (!ordered || !append_named(found, seen, ordered, true))
		return NULL;

	ordered = named_cells(table, prose_cells);

	if (!ordered || !append_named(found, seen, ordered, false))
		return NULL;

	return found;
}
