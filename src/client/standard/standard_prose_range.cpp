/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Bit positions a standard states in a rule instead of in its diagram: links
 * a range written in one normative rule to the one field of the diagram the
 * rule names, and records what a reviewer decided about such a link.
 */

#include <client/standard/standard_prose_range.h>

#include <common/sp.h>
#include <common/sp_re.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_stated_range.h>

SP_EXC_DEFINE(ProseRangeError, RuntimeError);

/*
 * A numbered statement opens a sentence a range can be scoped to. Splitting
 * here keeps one rule's range from being read against another rule's field
 * name.
 */

#define STATEMENT                                                                    \
	"(?=\\b(?:Rule|Requirement|Recommendation|Permission|Observation|Suggestion)" \
	"\\s+\\d+(?:\\.\\d+)*-\\d+\\s*:)"

/*
 * The document quotes the subfield it is talking about. That quoting is what
 * separates "the X subfield ... bits 31-28" from a sentence that merely
 * mentions a bit.
 */

#define QUOTED_NAME "[\\u201c\"]([^\\u201d\"]{1,48})[\\u201d\"]"

/*
 * Which word of the structure the rule is talking about, in the document's
 * own ordinal. Used only to corroborate the word the diagram already assigned.
 */

#define ORDINAL_WORD                                                         \
	"\\b(?:(1st|first)|(2nd|second)|(3rd|third)|(4th|fourth)|(5th|fifth)" \
	"|(6th|sixth)|(7th|seventh)|(8th|eighth))\\s+(?:\\w+\\s+){0,2}?word\\b"

/* A name this short is a letter on a diagram, not a subfield to match on. */

#define MIN_NAME_CHARS 3
#define FIELD_NOUN "\\b(sub)?field\\b"
#define PUNCTUATION "[^a-z0-9 ]+"
#define SPACES "\\s+"
#define FINGERPRINT "^lnk-[0-9a-f]{16}$"

/**
 * @brief Modalities a statement must carry before its numbers may position a field.
 *
 * A recommendation or an example describes; only a requirement requires.
 *
 * @return The set of accepted content-type names.
 */

const Set *standard_prose_range_normative_modalities(void)
{
	static Set *modalities;

	if (!modalities)
		modalities = Set::of("REQUIREMENT", NULL);

	return modalities;
}

/**
 * @brief Serialized name of a match method.
 *
 * @param method  Match method.
 * @return "EXACT_NORMALIZED_NAME".
 */

const char *match_method_str(enum match_method method)
{
	(void)method;

	return "EXACT_NORMALIZED_NAME";
}

/**
 * @brief Serialized name of a link status.
 *
 * @param status  Link status.
 * @return "LINKED" or "REJECTED".
 */

const char *link_status_str(enum link_status status)
{
	return status == LINK_STATUS_LINKED ? "LINKED" : "REJECTED";
}

/**
 * @brief Reduces a field name to what two spellings of it must share.
 *
 * Case, spacing and punctuation only, plus the noun "field"/"subfield" which
 * the prose adds and the diagram usually does not. Nothing guesses at
 * meaning: two names match or they do not.
 *
 * @param text  Field name as printed.
 * @return The normalized name.
 */

char *standard_prose_range_normalize_field_name(const char *text)
{
	char *value = Re::sub_p(SPACES, 0, " ", sp_lower(sp_strip(text)), 0);

	value = Re::sub_p(FIELD_NOUN, SP_RE_I, " ", value, 0);

	return sp_strip(Re::sub_p(SPACES, 0, " ", Re::sub_p(PUNCTUATION, 0, " ", value, 0),
				    0));
}

/**
 * @brief Splits a text into its numbered statements, so a range cannot cross rules.
 *
 * @param text  Text of one unit.
 * @return Vector of struct standard_prose_range_statement *, empty pieces left out.
 */

Vec *standard_prose_range_normative_statements(const char *text)
{
	char *flat = Re::sub_p(SPACES, 0, " ", sp_strip(text ? text : ""), 0);
	Strv *parts = Re::split_p(STATEMENT, 0, flat, 0);
	Vec *statements = Vec::create();
	size_t i;

	for (i = 0; parts && i < parts->len; i++) {
		char *part = sp_strip(parts->items[i]);
		struct standard_prose_range_statement *statement;

		if (sp_empty(part))
			continue;

		statement = SP_NEW(struct standard_prose_range_statement);
		statement->index = (int64_t)i;
		statement->text = part;
		statements->push(statement);
	}

	return statements;
}

/**
 * @brief Orders integer values.
 *
 * @param a    First sp_val * holding an int.
 * @param b    Second sp_val * holding an int.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as the first is smaller, equal or larger.
 */

static int int_val_cmp(const void *a, const void *b, void *ctx)
{
	int64_t left = spv_as_int(static_cast<const sp_val*>(a), 0), right = spv_as_int(static_cast<const sp_val*>(b), 0);

	(void)ctx;

	return (left > right) - (left < right);
}

/**
 * @brief Finds the word a statement names, in the diagram's own numbering.
 *
 * "the second header word" is the second word the diagram lists, whatever it
 * happens to call it, so a diagram numbering from zero is read correctly.
 *
 * @param statement      One numbered statement.
 * @param diagram_words  List of int: the word numbers the diagram shows.
 * @return The word number as an int value; NULL when the statement names no word or
 *         the diagram has too few.
 */

sp_val *standard_prose_range_ordinal_word(const char *statement, const sp_val *diagram_words)
{
	Match *match = Re::search_p(ORDINAL_WORD, SP_RE_I, statement);
	sp_val *ordered = spv_list();
	size_t position = 0, i, n;

	if (!match)
		return NULL;

	while (Match::start(match, position + 1) < 0)
		position++;

	n = spv_is_list(diagram_words) ? spv_len(diagram_words) : 0;

	for (i = 0; i < n; i++) {
		sp_val *word = spv_int(spv_as_int(spv_at(diagram_words, (int64_t)i), 0));

		if (!spv_contains(ordered, word))
			spv_append(ordered, word);
	}

	spv_sort(ordered, int_val_cmp, NULL);

	return position < spv_len(ordered) ? spv_at(ordered, (int64_t)position) : NULL;
}

/**
 * @brief Creates an empty link.
 *
 * @return A zeroed link with no warnings and an empty fingerprint.
 */

StandardNormativeRangeLink *StandardNormativeRangeLink::create()
{
	StandardNormativeRangeLink *self =
		SP_NEW(StandardNormativeRangeLink);

	self->candidate_id = "";
	self->target_cell_id = "";
	self->target_label = "";
	self->normalized_name = "";
	self->quoted_name = "";
	self->requirement_source_id = "";
	self->range_text = "";
	self->warnings = Strv::create();
	self->link_fingerprint = "";

	return self;
}

/**
 * @brief Whether a link may position its field.
 *
 * @return true when linked and free of warnings.
 */

bool StandardNormativeRangeLink::usable() const
{
	return this->status == LINK_STATUS_LINKED && this->warnings->len == 0;
}

/**
 * @brief Serializes a link.
 *
 * @return A dict with one key per field, enums as their names, warnings as a list.
 */

sp_val *StandardNormativeRangeLink::to_val() const
{
	sp_val *value = spv_dict();

	spv_set_str(value, "candidate_id", this->candidate_id);
	spv_set_str(value, "target_cell_id", this->target_cell_id);
	spv_set_str(value, "target_label", this->target_label);
	spv_set_str(value, "normalized_name", this->normalized_name);
	spv_set_str(value, "quoted_name", this->quoted_name);
	spv_set_str(value, "requirement_source_id", this->requirement_source_id);
	spv_set_int(value, "statement_index", this->statement_index);
	spv_set_str(value, "range_text", this->range_text);
	spv_set_int(value, "high_bit", this->high_bit);
	spv_set_int(value, "low_bit", this->low_bit);
	spv_set_int(value, "width", this->width);
	spv_set(value, "word_index", spv_copy(this->word_index));
	spv_set(value, "ordinal_word_index", spv_copy(this->ordinal_word_index));
	spv_set_str(value, "match_method", match_method_str(this->match_method));
	spv_set_str(value, "status", link_status_str(this->status));
	spv_set(value, "warnings", spv_from_strv(this->warnings));
	spv_set_str(value, "link_fingerprint", this->link_fingerprint);

	return value;
}

/**
 * @brief Computes the fingerprint that names a link in a review.
 *
 * @param link  Link whose facts are bound.
 * @return "lnk-" followed by 16 hex digits.
 */

static char *fingerprint(const StandardNormativeRangeLink *link)
{
	sp_val *facts = spv_dict_of(
		"model", spv_str(STANDARD_PROSE_RANGE_PROSE_RANGE_MODEL_VERSION),
		"candidate", spv_str(link->candidate_id), "cell", spv_str(link->target_cell_id),
		"name", spv_str(link->normalized_name),
		"source", spv_str(link->requirement_source_id),
		"statement", spv_int(link->statement_index),
		"bits", spv_list_of(2, spv_int(link->high_bit), spv_int(link->low_bit)),
		"word", spv_copy(link->word_index), NULL);

	return sp_cat("lnk-", sp_slice(standard_schema_sha256_json(facts), 0, 16), NULL);
}

/**
 * @brief Creates an empty target.
 *
 * @return A zeroed target with an empty source list.
 */

ProseFieldTarget *ProseFieldTarget::create()
{
	ProseFieldTarget *self = SP_NEW(ProseFieldTarget);

	self->cell_id = "";
	self->label = "";
	self->source_ids = Strv::create();
	self->provenance = "";

	return self;
}

/**
 * @brief Orders links by the cell they position.
 *
 * @param a    First StandardNormativeRangeLink *.
 * @param b    Second StandardNormativeRangeLink *.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as the first cell id sorts before, with or after.
 */

static int link_cell_cmp(const void *a, const void *b, void *ctx)
{
	(void)ctx;

	return strcmp(((const StandardNormativeRangeLink *)a)->target_cell_id,
		      ((const StandardNormativeRangeLink *)b)->target_cell_id);
}

/**
 * @brief Whether two optional integer values are equal, NULL standing for none.
 *
 * @param a  Int value or NULL.
 * @param b  Int value or NULL.
 * @return true when both are NULL or both hold the same integer.
 */

static bool same_word(const sp_val *a, const sp_val *b)
{
	if (spv_is_none(a) || spv_is_none(b))
		return spv_is_none(a) && spv_is_none(b);

	return spv_eq(a, b);
}

/**
 * @brief Finds every link the evidence supports, and every one it refuses, with reasons.
 *
 * A statement qualifies only when it is a requirement, cites canonical text,
 * carries exactly one range and exactly one quoted name, names a word, and
 * that name picks out exactly one unpositioned field of this diagram in the
 * same section. Anything less is returned as a refusal, never as a link.
 *
 * @param targets        Vector of ProseFieldTarget *.
 * @param units          Vector of StandardDocumentUnit *.
 * @param candidate_id   Identifier of the bitfield candidate the targets belong to.
 * @param sections       Sections the diagram cites; NULL or empty accepts any section.
 * @param diagram_words  List of int: the word numbers the diagram shows.
 * @param word_width     Width of one word; STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH by default.
 * @param refused        Receives a vector of StandardNormativeRangeLink *, the
 *                       refusals; may be NULL when not wanted.
 * @return Vector of StandardNormativeRangeLink *, the settled links ordered
 *         by target cell.
 */

Vec *standard_prose_range_normative_range_links(const Vec *targets,
		const Vec *units, const char *candidate_id,
		const Set *sections, const sp_val *diagram_words,
		int64_t word_width, Vec **refused_out)
{
	Map *by_name = Map::create();	/* name -> Vec of targets */
	Map *proposals = Map::create();	/* cell id -> Vec of links */
	Vec *linked = Vec::create(), *refused = Vec::create(), *settled = Vec::create();
	Set *keep = Set::create();
	RangeContext *context = RangeContext::create();
	const char *cell_id;
	Vec *group;
	size_t t, u, s, i;

	for (t = 0; targets && t < targets->len; t++) {
		ProseFieldTarget *target = static_cast<ProseFieldTarget*>(targets->items[t]);
		char *name = standard_prose_range_normalize_field_name(target->label);

		(static_cast<Vec*>(by_name->setdefault(name, Vec::create())))->push(target);
	}

	context->in_bitfield_region = true;
	context->word_width = word_width;

	for (u = 0; units && u < units->len; u++) {
		const StandardDocumentUnit *unit = static_cast<const StandardDocumentUnit*>(units->items[u]);
		const char *modality = standard_content_type_str(unit->content_type);
		const char *section = unit->section;
		const char *source_id = unit->source_id ? unit->source_id : "";
		Vec *statements = standard_prose_range_normative_statements(unit->text);

		for (s = 0; s < statements->len; s++) {
			struct standard_prose_range_statement *statement = static_cast<struct standard_prose_range_statement*>(statements->items[s]);
			Vec *parsed = standard_stated_range_parse_stated_ranges(
				statement->text, context);
			Vec *ranges = Vec::create(), *matches;
			Strv *names, *reasons = Strv::create();
			StandardNormativeRangeLink *link;
			ProseFieldTarget *target;
			ParsedBitRange *first;
			const char *name;
			sp_val *ordinal;

			for (i = 0; i < parsed->len; i++)
				if (SP_VEC_AT(ParsedBitRange, parsed, i)->high_bit <
				    word_width)
					ranges->push(parsed->items[i]);

			if (ranges->len == 0)
				continue;

			names = Re::findall_p(QUOTED_NAME, 0, statement->text);

			if (!Set::has(standard_prose_range_normative_modalities(), modality))
				reasons->push(STANDARD_PROSE_RANGE_NOT_NORMATIVE);

			if (sp_empty(source_id))
				reasons->push(STANDARD_PROSE_RANGE_NO_CANONICAL_PROVENANCE);

			if (ranges->len > 1)
				reasons->push(
					     STANDARD_PROSE_RANGE_MULTIPLE_RANGES_IN_STATEMENT);

			if (names->len == 0)
				reasons->push(STANDARD_PROSE_RANGE_NO_QUOTED_FIELD_NAME);
			else if (names->len > 1)
				reasons->push(
					     STANDARD_PROSE_RANGE_MULTIPLE_NAMES_IN_STATEMENT);

			if (sections && Set::len(sections) > 0 &&
			    (!section || !Set::has(sections, section)))
				reasons->push(STANDARD_PROSE_RANGE_SECTION_MISMATCH);

			name = names->len ?
			       standard_prose_range_normalize_field_name(names->items[0]) : "";

			if (names->len && sp_cplen(name) < MIN_NAME_CHARS)
				reasons->push(STANDARD_PROSE_RANGE_NAME_TOO_SHORT);

			matches = NULL;

			if (!sp_empty(name))
				matches = static_cast<Vec*>(by_name->get(name));

			if (!matches)
				matches = Vec::create();

			if (!sp_empty(name) && matches->len == 0)
				reasons->push(STANDARD_PROSE_RANGE_NAME_MATCHES_NO_FIELD);
			else if (matches->len > 1)
				reasons->push(STANDARD_PROSE_RANGE_NAME_AMBIGUOUS);

			ordinal = standard_prose_range_ordinal_word(statement->text,
								    diagram_words);
			target = static_cast<ProseFieldTarget*>(matches->len == 1 ? matches->items[0] : NULL);

			if (!ordinal)
				reasons->push(
					     STANDARD_PROSE_RANGE_PROSE_RANGE_WORD_UNRESOLVED);
			else if (target && !same_word(target->word_index, ordinal))
				reasons->push(
					     STANDARD_PROSE_RANGE_PROSE_RANGE_WORD_UNRESOLVED);

			first = static_cast<ParsedBitRange*>(ranges->items[0]);

			if (first->high_bit >= word_width)
				reasons->push(STANDARD_PROSE_RANGE_RANGE_EXCEEDS_WORD_WIDTH);

			link = StandardNormativeRangeLink::create();
			link->candidate_id = candidate_id ? candidate_id : "";
			link->target_cell_id = target ? target->cell_id : "";
			link->target_label = target ? target->label : "";
			link->normalized_name = name;
			link->quoted_name = names->len ? names->items[0] : "";
			link->requirement_source_id = source_id;
			link->statement_index = statement->index;
			link->range_text = first->range_text;
			link->high_bit = first->high_bit;
			link->low_bit = first->low_bit;
			link->width = first->width;
			link->word_index = target && !spv_is_none(target->word_index) ?
					   target->word_index : NULL;
			link->ordinal_word_index = ordinal;
			link->match_method = MATCH_METHOD_EXACT_NORMALIZED_NAME;
			link->status = reasons->len ? LINK_STATUS_REJECTED : LINK_STATUS_LINKED;
			link->warnings = Strv::unique(reasons);
			link->link_fingerprint = fingerprint(link);
			(reasons->len ? refused : linked)->push(link);

			if (reasons->len == 0)
				(static_cast<Vec*>(proposals->setdefault(link->target_cell_id,
							      Vec::create())))->push(
					    link);
		}
	}

	/* A field two rules position differently is a field this cannot settle. */

	SP_MAP_FOREACH(proposals, cell_id, group) {
		StandardNormativeRangeLink *head;
		bool same = true;

		(void)cell_id;
		head = static_cast<StandardNormativeRangeLink*>(group->items[0]);

		for (i = 1; i < group->len; i++) {
			StandardNormativeRangeLink *item = static_cast<StandardNormativeRangeLink*>(group->items[i]);

			if (item->high_bit != head->high_bit || item->low_bit != head->low_bit)
				same = false;
		}

		if (same) {
			settled->push(head);
			continue;
		}

		for (i = 0; i < group->len; i++) {
			StandardNormativeRangeLink *copy =
				StandardNormativeRangeLink::create();

			*copy = *SP_VEC_AT(StandardNormativeRangeLink, group, i);
			copy->status = LINK_STATUS_REJECTED;
			copy->warnings =
				Strv::of(STANDARD_PROSE_RANGE_COMPETING_NORMATIVE_RANGES, NULL);
			refused->push(copy);
		}
	}

	for (i = 0; i < settled->len; i++)
		Set::add(keep, SP_VEC_AT(StandardNormativeRangeLink, settled,
					   i)->link_fingerprint);

	for (i = 0; i < linked->len; i++)
		if (!Set::has(keep, SP_VEC_AT(StandardNormativeRangeLink, linked,
						i)->link_fingerprint))
			refused->push(linked->items[i]);

	settled->sort(link_cell_cmp, NULL);

	if (refused_out)
		*refused_out = refused;

	return settled;
}

/**
 * @brief Creates a reviewed link with the defaults: empty strings, no word, role "FIELD".
 *
 * Fill the fields, then call StandardReviewedLink::post_init().
 *
 * @return The reviewed link, not yet validated.
 */

StandardReviewedLink *StandardReviewedLink::create()
{
	StandardReviewedLink *self = SP_NEW(StandardReviewedLink);

	self->link_fingerprint = "";
	self->target_cell_id = "";
	self->normative_source_id = "";
	self->role = "FIELD";

	return self;
}

/**
 * @brief Validates a filled reviewed link.
 *
 * @return 0 when valid; -1 with a pending error otherwise.
 * @exception ProseRangeError when the fingerprint is not "lnk-" and 16 hex digits, the
 *            field or source is missing, the role is unknown or the range is inverted.
 */

int StandardReviewedLink::post_init() const
{
	if (!Re::fullmatch_p(FINGERPRINT, 0, this->link_fingerprint)) {
		sp_raise(&ProseRangeError, "malformed normative link fingerprint");

		return -1;
	}

	if (sp_empty(this->target_cell_id) || sp_empty(this->normative_source_id)) {
		sp_raise(&ProseRangeError, "a reviewed link must name its field and source");

		return -1;
	}

	if (!sp_streq(this->role, "FIELD") && !sp_streq(this->role, "RESERVED")) {
		sp_raise(&ProseRangeError, "a linked field cannot be %s", sp_repr(this->role));

		return -1;
	}

	if (this->high_bit < this->low_bit) {
		sp_raise(&ProseRangeError, "reviewed link range is inverted");

		return -1;
	}

	return 0;
}

/**
 * @brief Gives exactly the facts the reviewer saw, in a form that can be compared.
 *
 * @return A list: fingerprint, target cell, source, high bit, low bit, word index.
 */

sp_val *StandardReviewedLink::bound() const
{
	return spv_list_of(6, spv_str(this->link_fingerprint), spv_str(this->target_cell_id),
			   spv_str(this->normative_source_id), spv_int(this->high_bit),
			   spv_int(this->low_bit), spv_copy(this->word_index));
}

/**
 * @brief Records a decision about a link.
 *
 * @param link      Link that was reviewed.
 * @param accepted  The reviewer's decision.
 * @param role      "FIELD" or "RESERVED"; NULL for "FIELD".
 * @return The reviewed link; NULL with a pending error on failure.
 * @exception ProseRangeError when the link's facts do not make a valid reviewed link.
 */

StandardReviewedLink *StandardReviewedLink::of(const StandardNormativeRangeLink *link,
							bool accepted, const char *role)
{
	StandardReviewedLink *self = StandardReviewedLink::create();

	self->link_fingerprint = link->link_fingerprint;
	self->target_cell_id = link->target_cell_id;
	self->normative_source_id = link->requirement_source_id;
	self->high_bit = link->high_bit;
	self->low_bit = link->low_bit;
	self->word_index = spv_is_none(link->word_index) ? NULL : link->word_index;
	self->accepted = accepted;
	self->role = role ? role : "FIELD";

	if (self->post_init() < 0)
		return NULL;

	return self;
}

/**
 * @brief Whether a decision was taken on exactly the facts a link carries now.
 *
 * @param link  Link as it stands.
 * @return true when the bound facts are equal; false with a pending error on failure.
 * @exception ProseRangeError when the link's facts do not make a valid reviewed link.
 */

bool StandardReviewedLink::matches(const StandardNormativeRangeLink *link) const
{
	StandardReviewedLink *other =
		StandardReviewedLink::of(link, this->accepted, this->role);

	if (!other)
		return false;

	return spv_eq(this->bound(), other->bound());
}

/**
 * @brief Serializes a reviewed link.
 *
 * @return A dict with one key per field.
 */

sp_val *StandardReviewedLink::to_val() const
{
	sp_val *value = spv_dict();

	spv_set_str(value, "link_fingerprint", this->link_fingerprint);
	spv_set_str(value, "target_cell_id", this->target_cell_id);
	spv_set_str(value, "normative_source_id", this->normative_source_id);
	spv_set_int(value, "high_bit", this->high_bit);
	spv_set_int(value, "low_bit", this->low_bit);
	spv_set(value, "word_index", spv_copy(this->word_index));
	spv_set_bool(value, "accepted", this->accepted);
	spv_set_str(value, "role", this->role);

	return value;
}

/**
 * @brief Name of a value's type, as conversion errors print it.
 *
 * @param v  Value.
 * @return "NoneType", "list", "dict" or another kind's name.
 */

static const char *type_name(const sp_val *v)
{
	if (spv_is_none(v))
		return "NoneType";

	if (spv_is_list(v))
		return "list";

	if (spv_is_dict(v))
		return "dict";

	return "object";
}

/**
 * @brief Reads one key of a serialized reviewed link.
 *
 * @param raw  Serialized reviewed link.
 * @param key  Key to read.
 * @param out  Receives the value, NULL for a stored null.
 * @return true when the key is present; false with ProseRangeError pending.
 * @exception ProseRangeError when the key is missing or raw is not a dict.
 */

static bool required(const sp_val *raw, const char *key, sp_val **out)
{
	if (!spv_is_dict(raw)) {
		sp_raise(&ProseRangeError, "malformed reviewed link: %s",
			 spv_is_list(raw) ? "list indices must be integers or slices, not str" :
			 sp_fmt("'%s' object is not subscriptable", type_name(raw)));

		return false;
	}

	if (!spv_has(raw, key)) {
		sp_raise(&ProseRangeError, "malformed reviewed link: %s", sp_repr(key));

		return false;
	}

	*out = spv_get(raw, key);

	return true;
}

/**
 * @brief Converts a stored value to an integer the way int() does.
 *
 * @param v    Stored value.
 * @param out  Receives the integer.
 * @return true on success; false with ProseRangeError pending.
 * @exception ProseRangeError when the value is not a number or a decimal string.
 */

static bool int_of(const sp_val *v, int64_t *out)
{
	if (spv_is_bool(v) || spv_is_int(v) || spv_is_float(v)) {
		*out = spv_as_int(v, 0);

		return true;
	}

	if (spv_is_str(v)) {
		if (sp_parse_int(spv_as_str(v), out))
			return true;

		sp_raise(&ProseRangeError,
			 "malformed reviewed link: invalid literal for int() with base 10: %s",
			 sp_repr(spv_as_str(v)));

		return false;
	}

	sp_raise(&ProseRangeError,
		 "malformed reviewed link: int() argument must be a string, a bytes-like "
		 "object or a real number, not '%s'", type_name(v));

	return false;
}

/**
 * @brief Reads a reviewed link back from its serialized form.
 *
 * @param raw  Dict written by StandardReviewedLink::to_val(); "role" may be absent.
 * @return The reviewed link; NULL with a pending error on failure.
 * @exception ProseRangeError when a key is missing, a value has the wrong type or the
 *            link does not validate.
 */

StandardReviewedLink *StandardReviewedLink::from_val(const sp_val *raw)
{
	StandardReviewedLink *self = StandardReviewedLink::create();
	sp_val *value, *word;

	if (!required(raw, "link_fingerprint", &value))
		return NULL;

	self->link_fingerprint = spv_to_str(value);

	if (!required(raw, "target_cell_id", &value))
		return NULL;

	self->target_cell_id = spv_to_str(value);

	if (!required(raw, "normative_source_id", &value))
		return NULL;

	self->normative_source_id = spv_to_str(value);

	if (!required(raw, "high_bit", &value) || !int_of(value, &self->high_bit))
		return NULL;

	if (!required(raw, "low_bit", &value) || !int_of(value, &self->low_bit))
		return NULL;

	word = spv_get(raw, "word_index");

	if (!spv_is_none(word)) {
		int64_t index;

		if (!int_of(word, &index))
			return NULL;

		self->word_index = spv_int(index);
	}

	if (!required(raw, "accepted", &value))
		return NULL;

	self->accepted = spv_truthy(value);
	self->role = spv_has(raw, "role") ? spv_to_str(spv_get(raw, "role")) : "FIELD";

	if (self->post_init() < 0)
		return NULL;

	return self;
}
