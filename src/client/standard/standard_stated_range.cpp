/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Bit positions the document states in its own words: the range syntaxes that
 * are recognised, the context that makes one believable, and how a stated
 * range compares with the ruler and with the measured span.
 */

#include <client/standard/standard_stated_range.h>

#include <common/sp.h>
#include <common/sp_re.h>

/*
 * A shorter run of consecutive labels is a fragment of a longer ruler far
 * more often than it is a ruler, and a fragment cannot say what lies outside
 * it.
 */

#define MIN_TRUSTED_RULER 8

#define SEPARATOR "(?:\\.\\.|\\u2026|[-\\u2010\\u2011\\u2012\\u2013\\u2014:])"

/*
 * Ordered: a form that names "bit" carries its own evidence, so it is tried
 * first and is recognised even inside another form's brackets.
 */

static const Syntax syntax_table[] = {
	{ SYNTAX_KIND_BITS_THROUGH,
	  "\\bbits?\\s+(\\d{1,2})\\s+(?:through|thru|to)\\s+(\\d{1,2})\\b", SP_RE_I, true },
	{ SYNTAX_KIND_BITS_DASH,
	  "\\bbits?\\s+(\\d{1,2})\\s*" SEPARATOR "\\s*(\\d{1,2})\\b", SP_RE_I, true },
	{ SYNTAX_KIND_BITS_SINGLE,
	  "\\bbit\\s+(\\d{1,2})\\b(?!\\s*(?:" SEPARATOR "|through|thru|to)\\s*\\d)",
	  SP_RE_I, true },
	{ SYNTAX_KIND_BRACKET_COLON,
	  "\\[\\s*(\\d{1,2})\\s*:\\s*(\\d{1,2})\\s*\\]", 0, false },
	{ SYNTAX_KIND_BRACKET_DASH,
	  "\\[\\s*(\\d{1,2})\\s*" SEPARATOR "\\s*(\\d{1,2})\\s*\\]", 0, false },
	{ SYNTAX_KIND_ANGLE_COLON,
	  "<\\s*(\\d{1,2})\\s*:\\s*(\\d{1,2})\\s*>", 0, false },
	{ SYNTAX_KIND_PAREN_DOTDOT,
	  "\\(\\s*(\\d{1,2})\\s*(?:\\.\\.|\\u2026)\\s*(\\d{1,2})\\s*\\)", 0, false },
	{ SYNTAX_KIND_PAREN_DASH,
	  "\\(\\s*(\\d{1,2})\\s*[-\\u2010\\u2011\\u2012\\u2013\\u2014]\\s*(\\d{1,2})\\s*\\)",
	  0, false },
};

/* Nouns that name a numbered thing in a document rather than a field. */

#define REFERENCE_NOUN                                                           \
	"version|clause|subclause|section|subsection|figure|fig|"                \
	"table|annex|appendix|page|pages|rule|note|observation|recommendation|"  \
	"requirement|permission|suggestion|part|chapter|paragraph|revision|rev|" \
	"date|dated|issue|edition|equation|eq|step|example|item|no|nr|num"

/*
 * "Figure 3-1", "clause 9.3", "Fig. 2": the noun names something the document
 * numbers, and the number is what makes it a reference rather than a name.
 */

#define DOCUMENT_REFERENCE "(?:^|[^\\w])(?:" REFERENCE_NOUN ")\\.?\\s*\\d+(?:[.\\-]\\d+)*\\b"

/* The noun alone in front of the range, with nothing naming anything around it. */

#define BARE_REFERENCE "^\\s*(?:" REFERENCE_NOUN ")[\\s.]*$"

/* A unit immediately after the numbers makes them a measurement, not a position. */

#define UNIT_SUFFIX                                                          \
	"^\\s*(?:[kKMGTmun\\u00b5p]?Hz|dB[mci]?|"                            \
	"[mun\\u00b5]?s(?:ec(?:onds?)?)?\\b|"                                \
	"[mck]?m\\b|[mun\\u00b5]?V\\b|[mun\\u00b5]?A\\b|[mkMG]?W\\b|"        \
	"deg(?:rees?)?\\b|"                                                  \
	"rad(?:ians?)?\\b|[kMG]?bps\\b|samples?\\b|%)"

/* "(2 Words, Optional)" counts words. It is not a position and never becomes one. */

#define COUNT_DESCRIPTOR \
	"\\(\\s*\\d+\\s+(?:word|byte|octet|bit|nibble|sample|record|entry|entries)s?\\b"

/* Enough to say the surroundings are talking about bits at all. */

#define BIT_TERMINOLOGY "\\bbits?\\b|\\bmsb\\b|\\blsb\\b|\\bbitmapped\\b"

/*
 * A field label names a field. A sentence that happens to mention a bit is
 * explaining something, and the bit it mentions is not that cell's position.
 */

#define SENTENCE "\\.\\s|\\.$"
#define MAX_LABEL_CHARS 90

/**
 * @brief Serialized name of a syntax kind.
 *
 * @param kind  Syntax kind.
 * @return The enumerator's name without its prefix, e.g. "PAREN_DASH".
 */

const char *Syntax::kind_str(enum syntax_kind kind)
{
	switch (kind) {
	case SYNTAX_KIND_PAREN_DASH:
		return "PAREN_DASH";
	case SYNTAX_KIND_PAREN_DOTDOT:
		return "PAREN_DOTDOT";
	case SYNTAX_KIND_BRACKET_COLON:
		return "BRACKET_COLON";
	case SYNTAX_KIND_BRACKET_DASH:
		return "BRACKET_DASH";
	case SYNTAX_KIND_ANGLE_COLON:
		return "ANGLE_COLON";
	case SYNTAX_KIND_BITS_DASH:
		return "BITS_DASH";
	case SYNTAX_KIND_BITS_THROUGH:
		return "BITS_THROUGH";
	case SYNTAX_KIND_BITS_SINGLE:
		return "BITS_SINGLE";
	}

	return "";
}

/**
 * @brief Serialized name of a range status.
 *
 * @param status  Range status.
 * @return "ACCEPTED" or "REJECTED".
 */

const char *range_status_str(enum range_status status)
{
	return status == RANGE_STATUS_ACCEPTED ? "ACCEPTED" : "REJECTED";
}

/**
 * @brief Serialized name of a range domain.
 *
 * @param domain  Range domain.
 * @return "WORD_LOCAL" or "EXCEEDS_WORD_WIDTH".
 */

const char *range_domain_str(enum range_domain domain)
{
	return domain == RANGE_DOMAIN_WORD_LOCAL ? "WORD_LOCAL" : "EXCEEDS_WORD_WIDTH";
}

/**
 * @brief Serialized name of a ruler agreement.
 *
 * @param agreement  Ruler agreement.
 * @return The enumerator's name without its prefix, e.g. "INSIDE_RULER".
 */

const char *ruler_agreement_str(enum ruler_agreement agreement)
{
	switch (agreement) {
	case RULER_AGREEMENT_INSIDE_RULER:
		return "INSIDE_RULER";
	case RULER_AGREEMENT_OUTSIDE_RULER:
		return "OUTSIDE_RULER";
	case RULER_AGREEMENT_NO_RULER:
		return "NO_RULER";
	case RULER_AGREEMENT_RULER_UNTRUSTED:
		return "RULER_UNTRUSTED";
	}

	return "";
}

/**
 * @brief Serialized name of a geometry agreement.
 *
 * @param agreement  Geometry agreement.
 * @return The enumerator's name without its prefix, e.g. "PARTIAL_OVERLAP".
 */

const char *geometry_agreement_str(enum geometry_agreement agreement)
{
	switch (agreement) {
	case GEOMETRY_AGREEMENT_AGREES:
		return "AGREES";
	case GEOMETRY_AGREEMENT_PARTIAL_OVERLAP:
		return "PARTIAL_OVERLAP";
	case GEOMETRY_AGREEMENT_CONTRADICTS:
		return "CONTRADICTS";
	case GEOMETRY_AGREEMENT_GEOMETRY_NOT_MEANINGFUL:
		return "GEOMETRY_NOT_MEANINGFUL";
	}

	return "";
}

/**
 * @brief Serialized name of a stated order.
 *
 * @param order  Stated order.
 * @return "HIGH_FIRST", "LOW_FIRST" or "SINGLE".
 */

const char *stated_order_str(enum stated_order order)
{
	switch (order) {
	case STATED_ORDER_HIGH_FIRST:
		return "HIGH_FIRST";
	case STATED_ORDER_LOW_FIRST:
		return "LOW_FIRST";
	case STATED_ORDER_SINGLE:
		return "SINGLE";
	}

	return "";
}

/**
 * @brief Whether a form that names bits by name needs no help from its surroundings.
 *
 * @param kind  Syntax kind.
 * @return true for the forms written with the word "bit".
 */

static bool self_evidencing(enum syntax_kind kind)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(syntax_table); i++)
		if (syntax_table[i].kind == kind)
			return syntax_table[i].keyword;

	return false;
}

/**
 * @brief Whether a bracketed pair is written in a form used for bit ranges only.
 *
 * @param kind  Syntax kind.
 * @return true for the square-bracket and angle-bracket forms.
 */

static bool strong_syntax(enum syntax_kind kind)
{
	return kind == SYNTAX_KIND_BRACKET_COLON || kind == SYNTAX_KIND_BRACKET_DASH ||
	       kind == SYNTAX_KIND_ANGLE_COLON;
}

/**
 * @brief Reads a list value as integers.
 *
 * @param list  List of int; anything else reads as empty.
 * @param n     Receives the number of items.
 * @return The items, in the list's order.
 */

static int64_t *ints_of(const sp_val *list, size_t *n)
{
	size_t len = spv_is_list(list) ? spv_len(list) : 0;
	int64_t *items = static_cast<int64_t*>(sp_alloc_atomic(sizeof(int64_t) * (len + 1)));
	size_t i;

	for (i = 0; i < len; i++)
		items[i] = spv_as_int(spv_at(list, (int64_t)i), 0);

	*n = len;

	return items;
}

/**
 * @brief Sorts integers in place and drops the repeated ones.
 *
 * @param items  Integers to sort.
 * @param n      Their number.
 * @return The number of distinct values, now at the front of the array.
 */

static size_t sorted_unique(int64_t *items, size_t n)
{
	size_t i, j, out = 0;

	for (i = 1; i < n; i++) {
		int64_t value = items[i];

		for (j = i; j > 0 && items[j - 1] > value; j--)
			items[j] = items[j - 1];

		items[j] = value;
	}

	for (i = 0; i < n; i++)
		if (out == 0 || items[out - 1] != items[i])
			items[out++] = items[i];

	return out;
}

/**
 * @brief Looks an integer up in an array.
 *
 * @param items  Integers.
 * @param n      Their number.
 * @param value  Integer looked for.
 * @return true when the array holds the value.
 */

static bool ints_contain(const int64_t *items, size_t n, int64_t value)
{
	size_t i;

	for (i = 0; i < n; i++)
		if (items[i] == value)
			return true;

	return false;
}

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

bool standard_stated_range_is_document_reference(const char *before)
{
	return Re::search_p(DOCUMENT_REFERENCE, SP_RE_I, before) != NULL ||
	       Re::match_p(BARE_REFERENCE, SP_RE_I, before) != NULL;
}

/**
 * @brief Whether a cell reads as a sentence rather than as a field label.
 *
 * @param text  Cell text.
 * @return true for a sentence or an over-long label.
 */

bool standard_stated_range_reads_as_prose(const char *text)
{
	const char *stripped = sp_strip(text);

	return Re::search_p(SENTENCE, 0, stripped) != NULL ||
	       sp_cplen(stripped) > MAX_LABEL_CHARS;
}

/**
 * @brief Whether a piece of text talks about bits at all.
 *
 * @param text  Text to inspect.
 * @return true when it names bits, an MSB or an LSB.
 */

bool standard_stated_range_mentions_bits(const char *text)
{
	return Re::search_p(BIT_TERMINOLOGY, SP_RE_I, text) != NULL;
}

/**
 * @brief Whether a text is a word, byte or octet count, which is never a bit range.
 *
 * @param text  Text to inspect.
 * @return true when it has the shape "(2 Words, ...".
 */

bool standard_stated_range_is_count_descriptor(const char *text)
{
	return Re::search_p(COUNT_DESCRIPTOR, SP_RE_I, text) != NULL;
}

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

bool standard_stated_range_ruler_is_trusted(const sp_val *labels, int64_t word_width)
{
	size_t count, n, i;
	int64_t *values = ints_of(labels, &count);
	int64_t width, limit;

	n = sorted_unique(values, count);

	if (n < MIN_TRUSTED_RULER || n != count)
		return false;

	for (i = 0; i < n; i++)
		if (values[i] != (int64_t)i)
			return false;

	width = values[n - 1] + 1;
	limit = word_width > STANDARD_STATED_RANGE_MAX_BIT + 1 ?
		word_width : STANDARD_STATED_RANGE_MAX_BIT + 1;

	return (width & (width - 1)) == 0 && width <= limit;
}

/**
 * @brief Creates a context that vouches for nothing.
 *
 * @return A context with no region, no ruler, no terminology and the default word width.
 */

RangeContext *RangeContext::create()
{
	RangeContext *self = SP_NEW(RangeContext);

	self->ruler_labels = spv_list();
	self->word_width = STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH;

	return self;
}

/**
 * @brief Whether anything in the context says bits are being discussed.
 *
 * @return true when a region, a ruler or bit terminology is present.
 */

bool RangeContext::bitfield_like() const
{
	return this->in_bitfield_region ||
	       (spv_is_list(this->ruler_labels) && spv_len(this->ruler_labels) > 0) ||
	       this->bit_terminology;
}

/**
 * @brief Creates an empty parsed range.
 *
 * @return A zeroed range with an empty warning list.
 */

ParsedBitRange *ParsedBitRange::create()
{
	ParsedBitRange *self = SP_NEW(ParsedBitRange);

	self->warnings = Strv::create();

	return self;
}

/**
 * @brief Serializes a parsed range.
 *
 * @return A dict with one key per field, enums as their names, warnings as a list.
 */

sp_val *ParsedBitRange::to_val() const
{
	sp_val *value = spv_dict();

	spv_set_str(value, "range_text", this->range_text);
	spv_set_int(value, "high_bit", this->high_bit);
	spv_set_int(value, "low_bit", this->low_bit);
	spv_set_int(value, "width", this->width);
	spv_set_str(value, "syntax_kind", Syntax::kind_str(this->syntax_kind));
	spv_set_str(value, "stated_order", stated_order_str(this->stated_order));
	spv_set_str(value, "domain", range_domain_str(this->domain));
	spv_set_str(value, "status", range_status_str(this->status));
	spv_set_int(value, "start", this->start);
	spv_set_int(value, "end", this->end);
	spv_set(value, "warnings", spv_from_strv(this->warnings));

	return value;
}

/** @brief One range token and the syntax that claimed it. */

struct found_token {
	enum syntax_kind kind;
	Match *match;
};

/**
 * @brief Orders range tokens by where they start.
 *
 * @param a    First struct found_token *.
 * @param b    Second struct found_token *.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as the first starts before, with or after the second.
 */

static int token_cmp(const void *a, const void *b, void *ctx)
{
	ssize_t left = Match::start(((const struct found_token *)a)->match, 0);
	ssize_t right = Match::start(((const struct found_token *)b)->match, 0);

	return (left > right) - (left < right);
}

/**
 * @brief Finds every range token in reading order, each claimed by one syntax only.
 *
 * @param text  Text to scan.
 * @return Vector of struct found_token *.
 */

static Vec *matches(const char *text)
{
	Vec *found = Vec::create();
	size_t s, i, k;

	for (s = 0; s < SP_ARRAY_LEN(syntax_table); s++) {
		Vec *all = Re::finditer_p(syntax_table[s].pattern,
						      syntax_table[s].flags, text);

		for (i = 0; all && i < all->len; i++) {
			Match *match = static_cast<Match*>(all->items[i]);
			struct found_token *token;
			bool overlaps = false;

			for (k = 0; k < found->len && !overlaps; k++) {
				Match *taken =
					SP_VEC_AT(struct found_token, found, k)->match;

				overlaps = Match::start(match, 0) < Match::end(taken, 0) &&
					   Match::start(taken, 0) < Match::end(match, 0);
			}

			if (overlaps)
				continue;

			token = SP_NEW(struct found_token);
			token->kind = syntax_table[s].kind;
			token->match = match;
			found->push(token);
		}
	}

	found->sort(token_cmp, NULL);

	return found;
}

/**
 * @brief Converts a byte offset of a text into a count of code points.
 *
 * @param text    Text the offset points into.
 * @param offset  Byte offset.
 * @return The number of code points before that offset.
 */

static int64_t cp_offset(const char *text, ssize_t offset)
{
	return (int64_t)sp_cplen(sp_strndup(text, (size_t)offset));
}

/**
 * @brief Finds every range token in a text, accepted or refused, in reading order.
 *
 * Refused tokens are returned too: a reviewer needs to see that something
 * range-shaped was found and why it was not believed.
 *
 * @param text     Text to parse.
 * @param context  Surroundings of the text; NULL for a context that vouches for nothing.
 * @return Vector of ParsedBitRange *.
 */

Vec *standard_stated_range_parse_stated_ranges(const char *text,
		const RangeContext *context)
{
	Vec *results = Vec::create();
	RangeContext local;
	Vec *found;
	size_t i, g;

	if (!text)
		text = "";

	local = context ? *context : *RangeContext::create();

	if (!local.bit_terminology && standard_stated_range_mentions_bits(text))
		local.bit_terminology = true;

	found = matches(text);

	for (i = 0; i < found->len; i++) {
		struct found_token *token = static_cast<struct found_token*>(found->items[i]);
		Match *match = token->match;
		enum syntax_kind kind = token->kind;
		Strv *groups = Match::groups(match);
		Strv *warnings = Strv::create();
		ParsedBitRange *parsed;
		ssize_t start = Match::start(match, 0);
		ssize_t end = Match::end(match, 0);
		int64_t numbers[2] = { 0, 0 };
		size_t count = 0, w;
		int64_t high, low;
		enum stated_order order;
		enum range_domain domain;
		bool blocking = false;

		for (g = 0; g < groups->len && count < 2; g++)
			if (groups->items[g] && sp_parse_int(groups->items[g], &numbers[count]))
				count++;

		if (count == 1)
			numbers[1] = numbers[0];

		high = numbers[0] > numbers[1] ? numbers[0] : numbers[1];
		low = numbers[0] < numbers[1] ? numbers[0] : numbers[1];
		order = count == 1 ? STATED_ORDER_SINGLE :
			numbers[0] > numbers[1] ? STATED_ORDER_HIGH_FIRST : STATED_ORDER_LOW_FIRST;
		domain = high < local.word_width ? RANGE_DOMAIN_WORD_LOCAL :
						   RANGE_DOMAIN_EXCEEDS_WORD_WIDTH;

		if (standard_stated_range_is_document_reference(sp_strndup(text, (size_t)start)))
			warnings->push(STANDARD_STATED_RANGE_DISQUALIFYING_CONTEXT);

		if (Re::match_p(UNIT_SUFFIX, 0, text + end))
			warnings->push(STANDARD_STATED_RANGE_UNIT_FOLLOWS_RANGE);

		if (standard_stated_range_is_count_descriptor(Match::group(match, 0)))
			warnings->push(STANDARD_STATED_RANGE_COUNT_DESCRIPTOR);

		if (standard_stated_range_reads_as_prose(text))
			warnings->push(STANDARD_STATED_RANGE_PROSE_CONTEXT);

		if (high > STANDARD_STATED_RANGE_MAX_BIT)
			warnings->push(STANDARD_STATED_RANGE_RANGE_OUT_OF_BOUNDS);

		if (!self_evidencing(kind)) {
			if (!local.bitfield_like()) {
				warnings->push(STANDARD_STATED_RANGE_NO_BITFIELD_CONTEXT);
			} else if (order == STATED_ORDER_LOW_FIRST && !strong_syntax(kind)) {
				/*
				 * Written low first with nothing naming bits, a pair
				 * in brackets is as likely to be a scale or a count
				 * as a bit range. Refuse it.
				 */

				warnings->push(
					     STANDARD_STATED_RANGE_AMBIGUOUS_ASCENDING_RANGE);
			}
		}

		if (domain == RANGE_DOMAIN_EXCEEDS_WORD_WIDTH)
			warnings->push(STANDARD_STATED_RANGE_RANGE_EXCEEDS_WORD_WIDTH);

		for (w = 0; w < warnings->len; w++)
			if (!sp_streq(warnings->items[w],
				      STANDARD_STATED_RANGE_RANGE_EXCEEDS_WORD_WIDTH))
				blocking = true;

		parsed = ParsedBitRange::create();
		parsed->range_text = sp_strdup(Match::group(match, 0));
		parsed->high_bit = high;
		parsed->low_bit = low;
		parsed->width = high - low + 1;
		parsed->syntax_kind = kind;
		parsed->stated_order = order;
		parsed->domain = domain;
		parsed->status = blocking ? RANGE_STATUS_REJECTED : RANGE_STATUS_ACCEPTED;
		parsed->start = cp_offset(text, start);
		parsed->end = cp_offset(text, end);
		parsed->warnings = warnings;
		results->push(parsed);
	}

	return results;
}

/**
 * @brief Finds the range tokens of a text that were accepted.
 *
 * @param text     Text to parse.
 * @param context  Surroundings of the text; NULL for a context that vouches for nothing.
 * @return Vector of ParsedBitRange *, all with status ACCEPTED.
 */

Vec *standard_stated_range_accepted_ranges(const char *text,
		const RangeContext *context)
{
	Vec *all = standard_stated_range_parse_stated_ranges(text, context);
	Vec *accepted = Vec::create();
	size_t i;

	for (i = 0; i < all->len; i++)
		if (SP_VEC_AT(ParsedBitRange, all, i)->status == RANGE_STATUS_ACCEPTED)
			accepted->push(all->items[i]);

	return accepted;
}

/**
 * @brief Builds the label without its range token.
 *
 * @param text    Normative label, left unchanged.
 * @param parsed  Range token found in that label.
 * @return The label for display; the stripped text itself when nothing else remains.
 */

char *standard_stated_range_display_label(const char *text,
		const ParsedBitRange *parsed)
{
	char *stripped, *label;

	stripped = sp_cat(sp_cpslice(text, 0, parsed->start), " ",
			  sp_cpslice(text, parsed->end, SP_END), NULL);
	stripped = sp_strip(Re::sub_p("\\s+", 0, " ", stripped, 0));
	stripped = Re::sub_p("\\s+([,;:.])", 0, "\\1", stripped, 0);
	label = sp_strip(Re::sub_p("[\\s,;:\\-\\u2013]+$", 0, "", stripped, 0));

	return sp_empty(label) ? sp_strip(text) : label;
}

/**
 * @brief Says whether a visible ruler vouches for a stated range, if one can.
 *
 * @param parsed      Stated range.
 * @param labels      List of int: the visible ruler labels. NULL reads as empty.
 * @param word_width  Width of one word; STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH by default.
 * @return The ruler's verdict.
 */

enum ruler_agreement standard_stated_range_agreement_with_ruler(
		const ParsedBitRange *parsed, const sp_val *labels,
		int64_t word_width)
{
	size_t n;
	int64_t *domain = ints_of(labels, &n);
	int64_t bit;

	if (n == 0)
		return RULER_AGREEMENT_NO_RULER;

	if (!standard_stated_range_ruler_is_trusted(labels, word_width))
		return RULER_AGREEMENT_RULER_UNTRUSTED;

	for (bit = parsed->low_bit; bit <= parsed->high_bit; bit++)
		if (!ints_contain(domain, n, bit))
			return RULER_AGREEMENT_OUTSIDE_RULER;

	return RULER_AGREEMENT_INSIDE_RULER;
}

/**
 * @brief Compares the measured span with a stated range, for the audit trail only.
 *
 * @param parsed          Stated range.
 * @param covered_labels  List of int: ruler labels the cell's box covers. NULL reads as empty.
 * @param ruler_trusted   Whether the ruler is a whole one.
 * @return How the two compare.
 */

enum geometry_agreement standard_stated_range_agreement_with_geometry(
		const ParsedBitRange *parsed, const sp_val *covered_labels,
		bool ruler_trusted)
{
	size_t n, i;
	int64_t *measured = ints_of(covered_labels, &n);
	bool equal = true, overlap = false;
	int64_t bit;

	if (n == 0 || !ruler_trusted)
		return GEOMETRY_AGREEMENT_GEOMETRY_NOT_MEANINGFUL;

	n = sorted_unique(measured, n);

	for (i = 0; i < n; i++) {
		if (measured[i] >= parsed->low_bit && measured[i] <= parsed->high_bit)
			overlap = true;
		else
			equal = false;
	}

	for (bit = parsed->low_bit; bit <= parsed->high_bit && equal; bit++)
		equal = ints_contain(measured, n, bit);

	if (equal)
		return GEOMETRY_AGREEMENT_AGREES;

	return overlap ? GEOMETRY_AGREEMENT_PARTIAL_OVERLAP : GEOMETRY_AGREEMENT_CONTRADICTS;
}

/**
 * @brief Creates an empty stated range.
 *
 * @return A zeroed range with empty source and warning lists.
 */

StandardStatedBitRange *StandardStatedBitRange::create()
{
	StandardStatedBitRange *self = SP_NEW(StandardStatedBitRange);

	self->supporting_source_ids = Strv::create();
	self->warnings = Strv::create();

	return self;
}

/**
 * @brief Whether the range itself can state a word-local position.
 *
 * @return true when accepted, word-local and not outside the ruler.
 */

bool StandardStatedBitRange::positional() const
{
	return this->status == RANGE_STATUS_ACCEPTED &&
	       this->domain == RANGE_DOMAIN_WORD_LOCAL &&
	       this->ruler_agreement != RULER_AGREEMENT_OUTSIDE_RULER;
}

/**
 * @brief Whether the range is positional and cited.
 *
 * Promotion needs both; showing a reviewer does not.
 *
 * @return true when positional with at least one supporting source.
 */

bool StandardStatedBitRange::promotable() const
{
	return this->positional() &&
	       this->supporting_source_ids && this->supporting_source_ids->len > 0;
}

/**
 * @brief Serializes a stated range.
 *
 * @return A dict with one key per field, enums as their names, lists as lists.
 */

sp_val *StandardStatedBitRange::to_val() const
{
	sp_val *value = spv_dict();

	spv_set_str(value, "raw_source_cell_id", this->raw_source_cell_id);
	spv_set(value, "supporting_source_ids", spv_from_strv(this->supporting_source_ids));
	spv_set_str(value, "provenance_grade", this->provenance_grade);
	spv_set_str(value, "normative_label", this->normative_label);
	spv_set_str(value, "display_label", this->display_label);
	spv_set_str(value, "range_text", this->range_text);
	spv_set_int(value, "high_bit", this->high_bit);
	spv_set_int(value, "low_bit", this->low_bit);
	spv_set_int(value, "width", this->width);
	spv_set_str(value, "syntax_kind", Syntax::kind_str(this->syntax_kind));
	spv_set_str(value, "stated_order", stated_order_str(this->stated_order));
	spv_set_str(value, "domain", range_domain_str(this->domain));
	spv_set_str(value, "ruler_agreement", ruler_agreement_str(this->ruler_agreement));
	spv_set_str(value, "geometry_agreement",
		    geometry_agreement_str(this->geometry_agreement));
	spv_set_bool(value, "geometry_conflict", this->geometry_conflict);
	spv_set_str(value, "status", range_status_str(this->status));
	spv_set(value, "warnings", spv_from_strv(this->warnings));

	return value;
}

/**
 * @brief Binds every range token in one cell to the cell's canonical provenance.
 *
 * @param text            Cell text, the normative label.
 * @param cell_id         Identifier of the cell.
 * @param source_ids      Canonical sources the cell cites. NULL reads as empty.
 * @param provenance      Provenance grade of the cell.
 * @param context         Surroundings of the cell; NULL for a context that vouches for nothing.
 * @param covered_labels  List of int: ruler labels the cell's box covers. NULL reads as empty.
 * @return Vector of StandardStatedBitRange *, in reading order.
 */

Vec *standard_stated_range_stated_ranges_for_cell(const char *text,
		const char *cell_id, const Strv *source_ids,
		const char *provenance, const RangeContext *context,
		const sp_val *covered_labels)
{
	Vec *bound = Vec::create();
	RangeContext local = context ? *context : *RangeContext::create();
	bool trusted = standard_stated_range_ruler_is_trusted(local.ruler_labels,
							      local.word_width);
	Vec *all = standard_stated_range_parse_stated_ranges(text, &local);
	size_t i;

	if (!text)
		text = "";

	for (i = 0; i < all->len; i++) {
		ParsedBitRange *parsed = static_cast<ParsedBitRange*>(all->items[i]);
		StandardStatedBitRange *range;
		Strv *warnings = parsed->warnings->copy();
		enum ruler_agreement ruler;
		enum geometry_agreement geometry;
		bool conflict;

		ruler = standard_stated_range_agreement_with_ruler(parsed, local.ruler_labels,
								   local.word_width);
		geometry = standard_stated_range_agreement_with_geometry(parsed, covered_labels,
									 trusted);

		if (ruler == RULER_AGREEMENT_OUTSIDE_RULER)
			warnings->push(STANDARD_STATED_RANGE_RANGE_OUTSIDE_RULER);

		conflict = geometry == GEOMETRY_AGREEMENT_PARTIAL_OVERLAP ||
			   geometry == GEOMETRY_AGREEMENT_CONTRADICTS;

		if (conflict)
			warnings->push(STANDARD_STATED_RANGE_GEOMETRY_RANGE_CONFLICT);

		range = StandardStatedBitRange::create();
		range->raw_source_cell_id = cell_id;
		range->supporting_source_ids = source_ids ? source_ids->copy() :
							    Strv::create();
		range->provenance_grade = provenance;
		range->normative_label = text;
		range->display_label = standard_stated_range_display_label(text, parsed);
		range->range_text = parsed->range_text;
		range->high_bit = parsed->high_bit;
		range->low_bit = parsed->low_bit;
		range->width = parsed->width;
		range->syntax_kind = parsed->syntax_kind;
		range->stated_order = parsed->stated_order;
		range->domain = parsed->domain;
		range->ruler_agreement = ruler;
		range->geometry_agreement = geometry;
		range->geometry_conflict = conflict;
		range->status = parsed->status == RANGE_STATUS_REJECTED ||
				ruler == RULER_AGREEMENT_OUTSIDE_RULER ?
				RANGE_STATUS_REJECTED : RANGE_STATUS_ACCEPTED;
		range->warnings = Strv::unique(warnings);
		bound->push(range);
	}

	return bound;
}
