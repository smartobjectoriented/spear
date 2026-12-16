/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * A 64-bit value written across two words: pairs a 63..32 segment with a
 * 31..0 segment only when the document itself shows they are halves of one
 * value, and records why every other pairing is refused.
 */

#include <client/standard/standard_value_pair.h>

#include <common/sp.h>
#include <common/sp_re.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_stated_range.h>
#include <client/standard/standard_word_association.h>

#define RULER_LABEL "^\\d{1,3}$"

/*
 * Everything that is not a letter or a digit is punctuation between words,
 * and the range token has already been cut out by the time this runs.
 */

#define NOT_WORD "[^0-9A-Za-z]+"

const int64_t standard_value_pair_high_segment[2] = { 63, 32 };
const int64_t standard_value_pair_low_segment[2] = { 31, 0 };

/**
 * @brief Serialized name of a segment role.
 *
 * @param role  Segment role.
 * @return "HIGH" or "LOW".
 */

const char *segment_role_str(enum segment_role role)
{
	return role == SEGMENT_ROLE_HIGH ? "HIGH" : "LOW";
}

/**
 * @brief Serialized name of a coordinate domain.
 *
 * @param domain  Coordinate domain.
 * @return "WORD_LOCAL" or "VALUE_LOCAL".
 */

const char *coordinate_domain_str(enum coordinate_domain domain)
{
	return domain == COORDINATE_DOMAIN_WORD_LOCAL ? "WORD_LOCAL" : "VALUE_LOCAL";
}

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

char *StandardValuePair::normalize_value_base(const char *text, const char *range_text)
{
	const char *value = text ? text : "";

	if (!sp_empty(range_text))
		value = sp_replace(value, range_text, " ");

	return sp_join(" ", sp_split(sp_upper(Re::sub_p(NOT_WORD, 0, " ", value, 0)), NULL));
}

/**
 * @brief Creates an empty segment.
 *
 * @return A zeroed segment with an empty source list.
 */

StandardValueSegment *StandardValueSegment::create()
{
	StandardValueSegment *self = SP_NEW(StandardValueSegment);

	self->cell_id = "";
	self->text = "";
	self->base = "";
	self->provenance = "";
	self->source_ids = Strv::create();
	self->range_text = "";

	return self;
}

/**
 * @brief Whether the declared numbers mean something other than word bits.
 *
 * @return true unless the segment declares the low half's range.
 */

bool StandardValueSegment::value_local() const
{
	return this->declared_msb != standard_value_pair_low_segment[0] ||
	       this->declared_lsb != standard_value_pair_low_segment[1];
}

/**
 * @brief Gives the coordinate system the segment's range is expressed in.
 *
 * @return VALUE_LOCAL for a value-local segment, else WORD_LOCAL.
 */

enum coordinate_domain StandardValueSegment::coordinate_domain() const
{
	return this->value_local() ? COORDINATE_DOMAIN_VALUE_LOCAL :
							  COORDINATE_DOMAIN_WORD_LOCAL;
}

/**
 * @brief Serializes a segment.
 *
 * @return A dict with one key per field plus "coordinate_domain", enums as their names.
 */

sp_val *StandardValueSegment::to_val() const
{
	sp_val *value = spv_dict();

	spv_set_str(value, "cell_id", this->cell_id);
	spv_set_str(value, "text", this->text);
	spv_set_str(value, "base", this->base);
	spv_set_int(value, "word_index", this->word_index);
	spv_set_int(value, "declared_msb", this->declared_msb);
	spv_set_int(value, "declared_lsb", this->declared_lsb);
	spv_set_str(value, "segment_role", segment_role_str(this->segment_role));
	spv_set_int(value, "segment_index", this->segment_index);
	spv_set_str(value, "provenance", this->provenance);
	spv_set(value, "source_ids", spv_from_strv(this->source_ids));
	spv_set_str(value, "range_text", this->range_text);
	spv_set_str(value, "coordinate_domain",
		    coordinate_domain_str(this->coordinate_domain()));

	return value;
}

/**
 * @brief Creates an empty pair.
 *
 * @return A zeroed pair whose projection source is STANDARD_VALUE_PAIR_ADJACENT_WORD_PAIR.
 */

StandardValuePair *StandardValuePair::create()
{
	StandardValuePair *self = SP_NEW(StandardValuePair);

	self->group_id = "";
	self->base = "";
	self->projection_source = STANDARD_VALUE_PAIR_ADJACENT_WORD_PAIR;

	return self;
}

/**
 * @brief Lists the pair's segments, high first.
 *
 * @return Vector of StandardValueSegment *.
 */

Vec *StandardValuePair::segments() const
{
	Vec *segments = Vec::create();

	segments->push(this->high);
	segments->push(this->low);

	return segments;
}

/**
 * @brief Lists the cells of the pair's segments, high first.
 *
 * @return The two cell identifiers.
 */

Strv *StandardValuePair::cell_ids() const
{
	return Strv::of(this->high->cell_id, this->low->cell_id, NULL);
}

/**
 * @brief Counts the pair's segments.
 *
 * @return The number of segments.
 */

int64_t StandardValuePair::segment_count() const
{
	return (int64_t)this->segments()->len;
}

/**
 * @brief Indexes the pair's segments by cell.
 *
 * @return Map of cell id to StandardValueSegment *.
 */

Map *StandardValuePair::by_cell() const
{
	Vec *segments = this->segments();
	Map *by_cell = Map::create();
	size_t i;

	for (i = 0; i < segments->len; i++)
		by_cell->set(SP_VEC_AT(StandardValueSegment, segments, i)->cell_id,
			   segments->items[i]);

	return by_cell;
}

/**
 * @brief Serializes a pair.
 *
 * @return A dict: "group_id", "base", "value_width", "projection_source",
 *         "segment_count" and "segments".
 */

sp_val *StandardValuePair::to_val() const
{
	Vec *segments = this->segments();
	sp_val *list = spv_list();
	size_t i;

	for (i = 0; i < segments->len; i++)
		spv_append(list, (static_cast<const StandardValueSegment*>(segments->items[i]))->to_val());

	return spv_dict_of("group_id", spv_str(this->group_id), "base", spv_str(this->base),
			   "value_width", spv_int(this->value_width),
			   "projection_source", spv_str(this->projection_source),
			   "segment_count", spv_int(this->segment_count()),
			   "segments", list, NULL);
}

/**
 * @brief Computes the identifier of a value group.
 *
 * @param base      Base name the segments share.
 * @param segments  Vector of StandardValueSegment *, high first.
 * @return "vgr-" followed by 16 hex digits.
 */

static char *group_id(const char *base, const Vec *segments)
{
	sp_val *items = spv_list();
	size_t i;

	for (i = 0; i < segments->len; i++) {
		const StandardValueSegment *item = static_cast<const StandardValueSegment*>(segments->items[i]);

		spv_append(items, spv_list_of(4, spv_str(item->cell_id),
					      spv_int(item->declared_msb),
					      spv_int(item->declared_lsb),
					      spv_int(item->word_index)));
	}

	return sp_cat("vgr-", sp_slice(standard_schema_sha256_json(spv_list_of(3, spv_str(base),
			spv_int(STANDARD_VALUE_PAIR_SUPPORTED_VALUE_WIDTH), items)), 0, 16),
		      NULL);
}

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
 * @brief Lists the cells that could name something: not the ruler, not the word column.
 *
 * @param bitfield  Bitfield candidate payload.
 * @param table     Table payload.
 * @return A list of cells in reading order; NULL with a pending error on failure.
 * @exception KeyError when the table, a row, a cell or a bit label lacks a key.
 */

static sp_val *candidate_cells(const sp_val *bitfield, const sp_val *table)
{
	Set *reserved = Set::create();
	struct standard_word_association_band *band;
	sp_val *heading, *index_cells, *rows, *found = spv_list();
	size_t i, r, c;

	index_cells = StandardWordAssociation::word_index_cells(table, &heading);

	if (!index_cells)
		return NULL;

	for (i = 0; i < spv_len(index_cells); i++) {
		sp_val *id = req(spv_at(index_cells, (int64_t)i), "cell_id");

		if (sp_err())
			return NULL;

		Set::add(reserved, spv_to_str(id));
	}

	if (heading) {
		sp_val *id = req(heading, "cell_id");

		if (sp_err())
			return NULL;

		Set::add(reserved, spv_to_str(id));
	}

	band = StandardWordAssociation::ruler_band(spv_get(bitfield, "bit_labels"));

	if (sp_err())
		return NULL;

	rows = req(table, "rows");

	if (sp_err())
		return NULL;

	for (r = 0; r < seq_len(rows); r++) {
		sp_val *cells = req(spv_at(rows, (int64_t)r), "cells");

		if (sp_err())
			return NULL;

		for (c = 0; c < seq_len(cells); c++) {
			sp_val *cell = spv_at(cells, (int64_t)c);
			char *text = text_of(cell);
			sp_val *id = req(cell, "cell_id"), *box;

			if (sp_err())
				return NULL;

			if (Set::has(reserved, spv_to_str(id)) ||
			    !spv_truthy(spv_get(cell, "semantic")) || sp_empty(text) ||
			    Re::match_p(RULER_LABEL, 0, text))
				continue;

			box = req(cell, "bbox");

			if (sp_err())
				return NULL;

			if (StandardWordAssociation::is_pure_numeric_ruler_cell(text, box, band))
				continue;

			spv_append(found, cell);
		}
	}

	return found;
}

/**
 * @brief Builds a refusal note: the common keys plus a reason and a detail.
 *
 * @param note    Dict of the keys every refusal of this group carries.
 * @param reason  Reason code.
 * @param detail  Explanation for a reviewer.
 * @return A new dict.
 */

static sp_val *refusal(const sp_val *note, const char *reason, const char *detail)
{
	sp_val *value = spv_copy(note);

	spv_set_str(value, "reason", reason);
	spv_set_str(value, "detail", detail);

	return value;
}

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

Vec *StandardValuePair::value_local_pairs(const sp_val *bitfield, const sp_val *table,
						    int64_t word_width, sp_val **refusals_out)
{
	Vec *pairs = Vec::create();
	Map *by_base = Map::create();	/* base -> Vec of segments */
	Map *associations;
	RangeContext *context;
	sp_val *refusals = spv_list(), *labels = spv_list(), *bit_labels, *cells;
	Strv *bases;
	size_t i, b;

	if (refusals_out)
		*refusals_out = refusals;

	if (word_width != STANDARD_VALUE_PAIR_SEGMENT_WIDTH) {
		spv_append(refusals, spv_dict_of(
			"reason", spv_str(STANDARD_VALUE_PAIR_WORD_WIDTH_UNSUPPORTED),
			"detail", spv_str(sp_fmt("value pairing supports %d-bit words and this "
						 "diagram uses %lld",
						 STANDARD_VALUE_PAIR_SEGMENT_WIDTH,
						 (long long)word_width)), NULL));

		return pairs;
	}

	bit_labels = spv_get(bitfield, "bit_labels");

	for (i = 0; i < seq_len(bit_labels); i++) {
		int64_t value = int_of(req(spv_at(bit_labels, (int64_t)i), "value"));

		if (sp_err())
			return NULL;

		spv_append(labels, spv_int(value));
	}

	context = RangeContext::create();
	context->in_bitfield_region = true;
	context->ruler_labels = labels;
	context->word_width = word_width;
	associations = StandardWordAssociation::associate_words(table);

	if (!associations)
		return NULL;

	cells = candidate_cells(bitfield, table);

	if (!cells)
		return NULL;

	for (i = 0; i < spv_len(cells); i++) {
		sp_val *cell = spv_at(cells, (int64_t)i);
		sp_val *text_val = req(cell, "text"), *id_val, *provenance, *sources;
		Vec *ranges;
		const StandardWordAssociation *association;
		StandardValueSegment *segment;
		ParsedBitRange *found;
		enum segment_role role;
		const char *text, *cell_id;
		char *base;
		size_t k;

		if (sp_err())
			return NULL;

		text = sp_strip(spv_to_str(text_val));
		ranges = standard_stated_range_accepted_ranges(text, context);

		/*
		 * A label carrying no range, or several, is not one half of one
		 * value. Both are ordinary and neither is worth a refusal note.
		 */

		if (ranges->len != 1)
			continue;

		found = static_cast<ParsedBitRange*>(ranges->items[0]);
		id_val = req(cell, "cell_id");

		if (sp_err())
			return NULL;

		cell_id = spv_to_str(id_val);

		if (!(found->high_bit == standard_value_pair_high_segment[0] &&
		      found->low_bit == standard_value_pair_high_segment[1]) &&
		    !(found->high_bit == standard_value_pair_low_segment[0] &&
		      found->low_bit == standard_value_pair_low_segment[1])) {
			if (found->domain == RANGE_DOMAIN_EXCEEDS_WORD_WIDTH)
				spv_append(refusals, spv_dict_of(
					"cell_id", spv_str(cell_id), "text", spv_str(text),
					"reason", spv_str(STANDARD_VALUE_PAIR_SEGMENT_WIDTH_UNSUPPORTED),
					"detail", spv_str(sp_fmt(
						"declared %lld..%lld is not %lld..%lld",
						(long long)found->high_bit, (long long)found->low_bit,
						(long long)standard_value_pair_high_segment[0],
						(long long)standard_value_pair_high_segment[1])),
					NULL));

			continue;
		}

		role = found->high_bit == standard_value_pair_high_segment[0] ?
		       SEGMENT_ROLE_HIGH : SEGMENT_ROLE_LOW;
		base = StandardValuePair::normalize_value_base(text, found->range_text);
		association = static_cast<const StandardWordAssociation*>(associations->get(cell_id));

		if (!association)
			association = StandardWordAssociation::unresolved();

		segment = StandardValueSegment::create();
		segment->cell_id = cell_id;
		segment->text = text;
		segment->base = base;
		segment->word_index =
			association->association_source == ASSOCIATION_SOURCE_EXPLICIT_WORD_INDEX &&
			!spv_is_none(association->word_index) ?
			spv_as_int(association->word_index, -1) : -1;
		segment->declared_msb = found->high_bit;
		segment->declared_lsb = found->low_bit;
		segment->segment_role = role;
		segment->segment_index = role == SEGMENT_ROLE_HIGH ? 0 : 1;
		provenance = req(cell, "provenance");

		if (sp_err())
			return NULL;

		segment->provenance = spv_to_str(provenance);
		sources = spv_get(cell, "source_ids");

		for (k = 0; k < seq_len(sources); k++)
			segment->source_ids->push(spv_to_str(spv_at(sources, (int64_t)k)));

		segment->range_text = found->range_text;
		(static_cast<Vec*>(by_base->setdefault(base, Vec::create())))->push(segment);
	}

	bases = (Map::keys(by_base))->sorted();

	for (b = 0; b < bases->len; b++) {
		const char *base = bases->items[b];
		Vec *members = static_cast<Vec*>(by_base->get(base));
		Vec *highs = Vec::create(), *lows = Vec::create();
		Strv *ids = Strv::create();
		StandardValueSegment *high, *low;
		StandardValuePair *pair;
		sp_val *note;

		for (i = 0; i < members->len; i++) {
			StandardValueSegment *item = static_cast<StandardValueSegment*>(members->items[i]);

			(item->segment_role == SEGMENT_ROLE_HIGH ? highs : lows)->push(item);
			ids->push(item->cell_id);
		}

		/*
		 * A plain word-local 31..0 label, which is the common case and not
		 * a value at all. Only say something when a high half was there.
		 */

		if (highs->len == 0)
			continue;

		note = spv_dict_of("base", spv_str(base),
				   "cell_ids", spv_from_strv(ids->sorted()), NULL);

		if (highs->len > 1 || lows->len > 1) {
			spv_append(refusals, refusal(note, STANDARD_VALUE_PAIR_AMBIGUOUS_SEGMENTS,
				sp_fmt("%zu high and %zu low segments share this name",
				       highs->len, lows->len)));
			continue;
		}

		if (lows->len == 0) {
			spv_append(refusals, refusal(note, STANDARD_VALUE_PAIR_NO_LOW_SEGMENT,
				sp_fmt("nothing states the matching %lld..%lld half",
				       (long long)standard_value_pair_low_segment[0],
				       (long long)standard_value_pair_low_segment[1])));
			continue;
		}

		high = static_cast<StandardValueSegment*>(highs->items[0]);
		low = static_cast<StandardValueSegment*>(lows->items[0]);

		if (high->word_index < 0 || low->word_index < 0) {
			spv_append(refusals, refusal(note,
				STANDARD_VALUE_PAIR_WORD_IDENTITY_NOT_EXPLICIT,
				"a projected segment needs an explicit word number, not a "
				"measured row"));
			continue;
		}

		if (low->word_index != high->word_index + 1) {
			const char *reason = low->word_index < high->word_index ?
				STANDARD_VALUE_PAIR_WORD_ORDER_REVERSED :
				STANDARD_VALUE_PAIR_WORDS_NOT_ADJACENT;

			spv_append(refusals, refusal(note, reason,
				sp_fmt("high half is word %lld and low half is word %lld",
				       (long long)high->word_index, (long long)low->word_index)));
			continue;
		}

		if (!sp_streq(high->provenance, STANDARD_VALUE_PAIR_DIRECT_TEXT_MATCH) ||
		    !sp_streq(low->provenance, STANDARD_VALUE_PAIR_DIRECT_TEXT_MATCH)) {
			spv_append(refusals, refusal(note, STANDARD_VALUE_PAIR_PROVENANCE_NOT_DIRECT,
				"a projected segment needs the cell's own canonical text"));
			continue;
		}

		if (high->source_ids->len == 0 || low->source_ids->len == 0) {
			spv_append(refusals, refusal(note, STANDARD_VALUE_PAIR_NO_CANONICAL_SOURCE,
				"a segment cites no canonical source"));
			continue;
		}

		/*
		 * 63..32 and 31..0 cover 63..0 once each. Asserted rather than
		 * assumed, because the two constants are the whole reason the
		 * projection holds.
		 */

		if (!(high->declared_lsb > low->declared_msb ||
		      low->declared_lsb > high->declared_msb) ||
		    (low->declared_msb - low->declared_lsb + 1) +
		    (high->declared_msb - high->declared_lsb + 1) !=
		    STANDARD_VALUE_PAIR_SUPPORTED_VALUE_WIDTH) {
			spv_append(refusals, refusal(note,
				STANDARD_VALUE_PAIR_SEGMENT_WIDTH_UNSUPPORTED,
				"the two halves do not cover the value once"));
			continue;
		}

		pair = StandardValuePair::create();
		pair->base = base;
		pair->value_width = STANDARD_VALUE_PAIR_SUPPORTED_VALUE_WIDTH;
		pair->high = high;
		pair->low = low;
		pair->group_id = ::group_id(base, pair->segments());
		pairs->push(pair);
	}

	return pairs;
}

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

Map *StandardValuePair::pair_segments(const sp_val *bitfield, const sp_val *table,
						int64_t word_width)
{
	Vec *pairs = StandardValuePair::value_local_pairs(bitfield, table, word_width,
								     NULL);
	Map *members = Map::create();
	size_t i;

	if (!pairs)
		return NULL;

	for (i = 0; i < pairs->len; i++) {
		StandardValuePair *pair = static_cast<StandardValuePair*>(pairs->items[i]);
		Map *by_cell = pair->by_cell();
		const char *cell_id;
		StandardValueSegment *segment;

		SP_MAP_FOREACH(by_cell, cell_id, segment) {
			struct standard_value_pair_member *member =
				SP_NEW(struct standard_value_pair_member);

			member->pair = pair;
			member->segment = segment;
			members->set(cell_id, member);
		}
	}

	return members;
}
