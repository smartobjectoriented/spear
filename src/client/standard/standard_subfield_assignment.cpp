/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Which half of a word a packed 16-bit subfield sits in, read only from the
 * requirement prose that says so, with one bounded indirection to another
 * section's rule; anything absent, partial or contradictory is refused.
 */

#include <client/standard/standard_subfield_assignment.h>

#include <common/sp.h>
#include <common/sp_re.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_stated_range.h>

const int64_t standard_subfield_assignment_declared_range[2] = { 15, 0 };
const int64_t standard_subfield_assignment_high_bits[2] = { 31, 16 };
const int64_t standard_subfield_assignment_low_bits[2] = { 15, 0 };

#define NOT_WORD "[^0-9A-Za-z]+"

/* A label carries its own range, and the range is not part of the name. */

#define RANGE_TOKEN "\\(?\\s*\\d{1,2}\\s*\\.\\.\\s*\\d{1,2}\\s*\\)?"

#define HIGH_PHRASE "upper\\s+16\\s+bits|upper\\s+portion|bits\\s+31\\s*\\.\\.\\s*16"
#define LOW_PHRASE "lower\\s+16\\s+bits|lower\\s+portion|bits\\s+15\\s*\\.\\.\\s*0"
#define PORTION \
	"\\b(upper|lower)\\s+portion\\s*(?:\\(\\s*bits\\s*(\\d{1,2})\\s*\\.\\.\\s*(\\d{1,2})\\s*\\))?"
#define EXPRESS "shall\\s+express\\s+(?:the\\s+)?(.+?)(?:\\s+of\\s+|\\s*[.,;]|$)"
#define RESPECTIVELY                                                                    \
	"(?P<names>[^,]+?)\\s+and\\s+(?P<second>[^,]+?)\\s*,?\\s+which\\s+occupy\\s+the\\s+" \
	"(?P<first_slot>upper|lower)\\s+and\\s+(?P<second_slot>upper|lower)\\s+16\\s+bits"   \
	".*?\\brespectively\\b"
#define ALIAS                                                     \
	"^the\\s+(?P<name>.+?)\\s+field\\s+shall\\s+express\\s+(?:the\\s+)?" \
	"(?P<means>.+?)(?:\\s+of\\s+|\\s*[.,;]|$)"
#define SECTION_REFERENCE "\\bSection\\s+(\\d+(?:\\.\\d+)+)"
#define SUBJECT "^(?:the\\s+)?(?P<name>.+?)\\s+(?:shall|is|are)\\b"
#define DEFERRAL "follow the regulations|as (?:per|specified|given) in|shall .{0,40}\\bas per\\b"
#define DEFERRAL_SOURCE "follow the regulations|as (?:per|specified|given) in"

/*
 * Written ordinals the document mixes with digits: "third" and "3rd" and a
 * stray "rd" left behind when a superscript is extracted out of order.
 */

static const char *const ordinal_table[][2] = {
	{ "first", "1" }, { "second", "2" }, { "third", "3" }, { "fourth", "4" },
	{ "fifth", "5" }, { "sixth", "6" }, { "seventh", "7" }, { "eighth", "8" },
	{ "1st", "1" }, { "2nd", "2" }, { "3rd", "3" }, { "4th", "4" }, { "5th", "5" },
};

static const char *const ordinal_suffixes[] = { "st", "nd", "rd", "th" };

/*
 * Words that carry no identity: they name the container or the act, not the
 * quantity, and the document uses them inconsistently.
 */

static const char *const noise_words[] = {
	"the", "a", "an", "of", "field", "fields", "subfield", "subfields",
	"value", "values", "bit", "bits", "word", "format", "db", "dbm",
	"degrees", "degree", "radians", "hz", "optional", "required",
};

/**
 * @brief Serialized name of a packing slot.
 *
 * @param slot  Packing slot.
 * @return "HIGH_SLOT" or "LOW_SLOT".
 */

const char *packing_slot_str(enum packing_slot slot)
{
	return slot == PACKING_SLOT_HIGH_SLOT ? "HIGH_SLOT" : "LOW_SLOT";
}

/**
 * @brief Gives the physical bits of a half of the word.
 *
 * @param self  Packing slot.
 * @param msb   Receives the highest bit of the half.
 * @param lsb   Receives the lowest bit of the half.
 */

void packing_slot_bits(enum packing_slot self, int64_t *msb, int64_t *lsb)
{
	const int64_t *bits = self == PACKING_SLOT_HIGH_SLOT ?
			      standard_subfield_assignment_high_bits :
			      standard_subfield_assignment_low_bits;

	*msb = bits[0];
	*lsb = bits[1];
}

/**
 * @brief Serialized name of an assignment form.
 *
 * @param form  Assignment form.
 * @return "SUBJECT_NAMED", "PORTION_NAMED" or "RESPECTIVELY".
 */

const char *assignment_form_str(enum assignment_form form)
{
	switch (form) {
	case ASSIGNMENT_FORM_SUBJECT_NAMED:
		return "SUBJECT_NAMED";
	case ASSIGNMENT_FORM_PORTION_NAMED:
		return "PORTION_NAMED";
	case ASSIGNMENT_FORM_RESPECTIVELY:
		return "RESPECTIVELY";
	}

	return "";
}

/**
 * @brief Whether a word is one of a fixed list.
 *
 * @param word   Word to look up.
 * @param table  Words of the list.
 * @param n      Their number.
 * @return true when the list holds the word.
 */

static bool in_list(const char *word, const char *const *table, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		if (sp_streq(word, table[i]))
			return true;

	return false;
}

/**
 * @brief Reduces a quantity to its identity: its meaningful tokens, ordinals in digits.
 *
 * Bounded on purpose. Case, punctuation, units and container nouns come out;
 * "third" becomes "3" because the document writes the same quantity both
 * ways. Nothing matches on similarity, so two different quantities stay two
 * different quantities.
 *
 * @param text  Quantity name as printed, with or without its range token.
 * @return The tokens, in order.
 */

Strv *StandardSubfieldAssignment::normalize_quantity(const char *text)
{
	Strv *tokens = Strv::create(), *words;
	char *flat;
	size_t i, k;

	flat = Re::sub_p(RANGE_TOKEN, 0, " ", text ? text : "", 0);
	words = sp_split(sp_lower(Re::sub_p(NOT_WORD, 0, " ", flat, 0)), NULL);

	for (i = 0; i < words->len; i++) {
		const char *token = words->items[i];

		for (k = 0; k < SP_ARRAY_LEN(ordinal_table); k++) {
			if (sp_streq(token, ordinal_table[k][0])) {
				token = ordinal_table[k][1];
				break;
			}
		}

		/* A superscript extracted away from its number, as in "3 rd". */

		if (in_list(token, ordinal_suffixes, SP_ARRAY_LEN(ordinal_suffixes)))
			continue;

		if (in_list(token, noise_words, SP_ARRAY_LEN(noise_words)))
			continue;

		tokens->push(token);
	}

	return tokens;
}

/**
 * @brief Creates an empty assignment.
 *
 * @return A zeroed assignment with an empty token list and no bits.
 */

StandardSubfieldAssignment *StandardSubfieldAssignment::create()
{
	StandardSubfieldAssignment *self =
		SP_NEW(StandardSubfieldAssignment);

	self->name = "";
	self->normalized = Strv::create();
	self->source_id = "";
	self->section = "";

	return self;
}

/**
 * @brief Serializes an assignment.
 *
 * @return A dict with one key per field, enums as their names, tokens as a list.
 */

sp_val *StandardSubfieldAssignment::to_val() const
{
	sp_val *value = spv_dict();

	spv_set_str(value, "name", this->name);
	spv_set(value, "normalized", spv_from_strv(this->normalized));
	spv_set_str(value, "slot", packing_slot_str(this->slot));
	spv_set_str(value, "source_id", this->source_id);
	spv_set(value, "section", this->section ? spv_str(this->section) : NULL);
	spv_set_str(value, "form", assignment_form_str(this->form));
	spv_set_int(value, "statement", this->statement);
	spv_set(value, "msb", spv_copy(this->msb));
	spv_set(value, "lsb", spv_copy(this->lsb));

	return value;
}

/**
 * @brief Creates an empty alias.
 *
 * @return A zeroed alias with empty token lists.
 */

StandardQuantityAlias *StandardQuantityAlias::create()
{
	StandardQuantityAlias *self = SP_NEW(StandardQuantityAlias);

	self->name = "";
	self->normalized = Strv::create();
	self->means = Strv::create();
	self->source_id = "";

	return self;
}

/**
 * @brief Creates an empty packed slot.
 *
 * @return A zeroed slot with no cross reference and no alias.
 */

StandardPackedSlot *StandardPackedSlot::create()
{
	StandardPackedSlot *self = SP_NEW(StandardPackedSlot);

	self->cell_id = "";
	self->label = "";
	self->packing_group_id = "";
	self->authority = "";
	self->source_id = "";
	self->section = "";
	self->form = "";

	return self;
}

/**
 * @brief Serializes a packed slot.
 *
 * @return A dict with one key per field, the slot as its name, the alias as a list or None.
 */

sp_val *StandardPackedSlot::to_val() const
{
	sp_val *value = spv_dict();

	spv_set_str(value, "cell_id", this->cell_id);
	spv_set_str(value, "label", this->label);
	spv_set(value, "word_index", spv_copy(this->word_index));
	spv_set_str(value, "slot", packing_slot_str(this->slot));
	spv_set_int(value, "msb", this->msb);
	spv_set_int(value, "lsb", this->lsb);
	spv_set_int(value, "declared_msb", this->declared_msb);
	spv_set_int(value, "declared_lsb", this->declared_lsb);
	spv_set_int(value, "value_width", this->value_width);
	spv_set_str(value, "packing_group_id", this->packing_group_id);
	spv_set_str(value, "authority", this->authority);
	spv_set_str(value, "source_id", this->source_id);
	spv_set(value, "section", this->section ? spv_str(this->section) : NULL);
	spv_set_str(value, "form", this->form);
	spv_set(value, "cross_reference",
		this->cross_reference ? spv_str(this->cross_reference) : NULL);
	spv_set(value, "reference_source_id",
		this->reference_source_id ? spv_str(this->reference_source_id) : NULL);
	spv_set(value, "alias_of", this->alias_of && this->alias_of->len ?
		spv_from_strv(this->alias_of) : NULL);

	return value;
}

/** @brief One sentence of a unit and its position among the split pieces. */

struct sentence {
	int64_t index;
	const char *text;
};

/**
 * @brief Splits a unit's text into sentences after every period or colon.
 *
 * @param unit  Document unit.
 * @return Vector of struct sentence *, empty pieces left out but counted.
 */

static Vec *statements(const StandardDocumentUnit *unit)
{
	Strv *parts = Re::split_p("(?<=[.:])\\s+", 0, unit->text ? unit->text : "",
					      0);
	Vec *found = Vec::create();
	size_t i;

	for (i = 0; parts && i < parts->len; i++) {
		char *text = sp_strip(parts->items[i]);
		struct sentence *sentence;

		if (sp_empty(text))
			continue;

		sentence = SP_NEW(struct sentence);
		sentence->index = (int64_t)i;
		sentence->text = text;
		found->push(sentence);
	}

	return found;
}

/**
 * @brief Whether a unit is typed as a requirement.
 *
 * @param unit  Document unit.
 * @return true for requirement text.
 */

static bool is_requirement(const StandardDocumentUnit *unit)
{
	return sp_streq(standard_content_type_str(unit->content_type), "REQUIREMENT");
}

/**
 * @brief Builds one assignment.
 *
 * @param name       Name as written.
 * @param tokens     Its normalized tokens.
 * @param slot       Half of the word.
 * @param source_id  Unit the sentence comes from.
 * @param section    Section read.
 * @param form       Sentence shape.
 * @param statement  Index of the sentence in its unit.
 * @param msb        Highest bit.
 * @param lsb        Lowest bit.
 * @return The assignment.
 */

static StandardSubfieldAssignment *assignment_of(const char *name,
		Strv *tokens, enum packing_slot slot, const char *source_id,
		const char *section, enum assignment_form form, int64_t statement,
		int64_t msb, int64_t lsb)
{
	StandardSubfieldAssignment *self = StandardSubfieldAssignment::create();

	self->name = name;
	self->normalized = tokens;
	self->slot = slot;
	self->source_id = source_id;
	self->section = section;
	self->form = form;
	self->statement = statement;
	self->msb = spv_int(msb);
	self->lsb = spv_int(lsb);

	return self;
}

/**
 * @brief Finds every slot assignment and name definition one section states.
 *
 * Only requirement text of this one section is read. A sentence that does not
 * put a named quantity in a named half is not an assignment and is ignored
 * rather than guessed at.
 *
 * @param units    Vector of StandardDocumentUnit *.
 * @param section  Section whose rules are read.
 * @param aliases  Receives a vector of StandardQuantityAlias *; may be NULL
 *                 when not wanted.
 * @return Vector of StandardSubfieldAssignment *, in reading order.
 */

Vec *StandardSubfieldAssignment::subfield_assignments(const Vec *units,
								const char *section,
								Vec **aliases_out)
{
	Vec *found = Vec::create(), *aliases = Vec::create();
	size_t u, s;

	if (aliases_out)
		*aliases_out = aliases;

	for (u = 0; units && u < units->len; u++) {
		const StandardDocumentUnit *unit = static_cast<const StandardDocumentUnit*>(units->items[u]);
		const char *source_id;
		Vec *sentences;

		if (!sp_streq(unit->section, section) || !is_requirement(unit))
			continue;

		source_id = unit->source_id ? unit->source_id : "";
		sentences = statements(unit);

		for (s = 0; s < sentences->len; s++) {
			const struct sentence *item = static_cast<const struct sentence*>(sentences->items[s]);
			const char *sentence = item->text;
			Match *alias = Re::match_p(ALIAS, SP_RE_I, sentence);
			Match *both, *high, *low, *portion, *express, *subject;
			Strv *tokens;
			enum packing_slot slot;
			int64_t msb, lsb;

			if (alias && !Re::search_p(HIGH_PHRASE, SP_RE_I, sentence) &&
			    !Re::search_p(LOW_PHRASE, SP_RE_I, sentence)) {
				char *name = sp_strip(Match::named(alias, "name"));
				Strv *means = StandardSubfieldAssignment::normalize_quantity(
					Match::named(alias, "means"));
				Strv *own =
					StandardSubfieldAssignment::normalize_quantity(name);

				if (means->len && !Strv::eq(own, means)) {
					StandardQuantityAlias *entry =
						StandardQuantityAlias::create();

					entry->name = name;
					entry->normalized = own;
					entry->means = means;
					entry->source_id = source_id;
					aliases->push(entry);
				}
			}

			both = Re::search_p(RESPECTIVELY, SP_RE_I, sentence);

			if (both) {
				Strv *first_parts = sp_split(Match::named(both, "names"),
								       ",");
				const char *names[2];
				const char *slot_keys[2] = { "first_slot", "second_slot" };
				size_t k;

				/*
				 * "contains two 16-bit subfields, A and B": the list
				 * starts after the last comma before the first name.
				 */

				names[0] = first_parts->items[first_parts->len - 1];
				names[1] = Match::named(both, "second");

				for (k = 0; k < 2; k++) {
					enum packing_slot each = sp_streq(
						sp_lower(Match::named(both, slot_keys[k])),
						"upper") ? PACKING_SLOT_HIGH_SLOT :
							   PACKING_SLOT_LOW_SLOT;

					tokens = StandardSubfieldAssignment::normalize_quantity(
						names[k]);

					if (tokens->len == 0)
						continue;

					packing_slot_bits(each, &msb, &lsb);
					found->push(assignment_of(sp_strip(names[k]), tokens,
						each, source_id, section,
						ASSIGNMENT_FORM_RESPECTIVELY, item->index, msb, lsb));
				}

				continue;
			}

			high = Re::search_p(HIGH_PHRASE, SP_RE_I, sentence);
			low = Re::search_p(LOW_PHRASE, SP_RE_I, sentence);

			/*
			 * Neither half named, or both named in one sentence: not a
			 * statement this module is willing to read as an assignment.
			 */

			if ((high != NULL) == (low != NULL))
				continue;

			slot = high ? PACKING_SLOT_HIGH_SLOT : PACKING_SLOT_LOW_SLOT;
			portion = Re::search_p(PORTION, SP_RE_I, sentence);

			if (portion) {
				const char *stated_msb, *stated_lsb;

				express = Re::search_p(EXPRESS, SP_RE_I, sentence);

				if (!express)
					continue;

				tokens = StandardSubfieldAssignment::normalize_quantity(
					Match::group(express, 1));

				if (tokens->len == 0)
					continue;

				packing_slot_bits(slot, &msb, &lsb);
				stated_msb = Match::group(portion, 2);
				stated_lsb = Match::group(portion, 3);

				if (!sp_empty(stated_msb) && !sp_empty(stated_lsb)) {
					int64_t slot_msb = msb, slot_lsb = lsb;

					msb = sp_to_int(stated_msb);
					lsb = sp_to_int(stated_lsb);

					/* The words and the numbers disagree; say nothing. */

					if (msb != slot_msb || lsb != slot_lsb)
						continue;
				}

				found->push(assignment_of(sp_strip(Match::group(express, 1)),
					tokens, slot, source_id, section,
					ASSIGNMENT_FORM_PORTION_NAMED, item->index, msb, lsb));
				continue;
			}

			subject = Re::match_p(SUBJECT, SP_RE_I, sentence);

			if (!subject)
				continue;

			tokens = StandardSubfieldAssignment::normalize_quantity(
				Match::named(subject, "name"));

			if (tokens->len == 0)
				continue;

			packing_slot_bits(slot, &msb, &lsb);
			found->push(assignment_of(sp_strip(Match::named(subject, "name")),
				tokens, slot, source_id, section, ASSIGNMENT_FORM_SUBJECT_NAMED,
				item->index, msb, lsb));
		}
	}

	return found;
}

/**
 * @brief Lists the sections this one's rules explicitly defer to, in reading order.
 *
 * A deferral is only a pointer, so the sentence carrying it need not be typed
 * as a requirement; the target section's rules remain requirement-gated.
 *
 * @param units    Vector of StandardDocumentUnit *.
 * @param section  Section whose text is read.
 * @return The section numbers referred to, each once, the section itself left out.
 */

Strv *StandardSubfieldAssignment::referenced_sections(const Vec *units,
								const char *section)
{
	Strv *found = Strv::create();
	size_t u, s, m;

	for (u = 0; units && u < units->len; u++) {
		const StandardDocumentUnit *unit = static_cast<const StandardDocumentUnit*>(units->items[u]);
		Vec *sentences;

		if (!sp_streq(unit->section, section))
			continue;

		sentences = statements(unit);

		for (s = 0; s < sentences->len; s++) {
			const char *sentence = ((const struct sentence *)sentences->items[s])->text;
			Vec *matches;

			if (!Re::search_p(DEFERRAL, SP_RE_I, sentence))
				continue;

			matches = Re::finditer_p(SECTION_REFERENCE, SP_RE_I, sentence);

			for (m = 0; matches && m < matches->len; m++) {
				const char *value = Match::group(static_cast<const Match*>(matches->items[m]), 1);

				if (!sp_streq(value, section) && !found->contains(value))
					found->push(value);
			}
		}
	}

	return found;
}

/**
 * @brief Finds the unit whose sentence defers this section to another one.
 *
 * @param units    Vector of StandardDocumentUnit *.
 * @param section  Section whose text is read.
 * @return The unit's source id; NULL when no sentence defers.
 */

static const char *reference_source(const Vec *units, const char *section)
{
	size_t u, s;

	for (u = 0; units && u < units->len; u++) {
		const StandardDocumentUnit *unit = static_cast<const StandardDocumentUnit*>(units->items[u]);
		Vec *sentences;

		if (!sp_streq(unit->section, section))
			continue;

		sentences = statements(unit);

		for (s = 0; s < sentences->len; s++) {
			const char *sentence = ((const struct sentence *)sentences->items[s])->text;

			if (Re::search_p(SECTION_REFERENCE, SP_RE_I, sentence) &&
			    Re::search_p(DEFERRAL_SOURCE, SP_RE_I, sentence))
				return unit->source_id ? unit->source_id : "";
		}
	}

	return NULL;
}

/**
 * @brief Orders two values the way sorted() orders them.
 *
 * @param a    First sp_val *.
 * @param b    Second sp_val *.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int val_cmp(const void *a, const void *b, void *ctx)
{
	(void)ctx;

	return spv_cmp(static_cast<const sp_val*>(a), static_cast<const sp_val*>(b));
}

/**
 * @brief Computes the identifier of a packing group.
 *
 * @param section  Section the assignment came from.
 * @param members  List of [cell id, slot name] pairs.
 * @return "pkg-" followed by 16 hex digits.
 */

static char *packing_group_id(const char *section, sp_val *members)
{
	spv_sort(members, val_cmp, NULL);

	return sp_cat("pkg-", sp_slice(standard_schema_sha256_json(spv_list_of(2,
			section ? spv_str(section) : NULL, members)), 0, 16), NULL);
}

/**
 * @brief Whether every token of a name appears among a label's tokens.
 *
 * @param tokens  Tokens of the name; an empty list never matches.
 * @param label   Tokens of the label.
 * @return true when the name's tokens are a non-empty subset of the label's.
 */

static bool tokens_within(const Strv *tokens, const Strv *label)
{
	size_t i;

	if (!tokens || tokens->len == 0)
		return false;

	for (i = 0; i < tokens->len; i++)
		if (!label->contains(tokens->items[i]))
			return false;

	return true;
}

/**
 * @brief Lists the candidate labels a set of tokens names.
 *
 * @param tokens      Tokens of the name.
 * @param candidates  Map of cell id to Strv * of label tokens.
 * @return The matching cell ids, in the map's order.
 */

static Strv *hits_of(const Strv *tokens, const Map *candidates)
{
	Strv *hits = Strv::create();
	const char *cell;
	Strv *label;

	SP_MAP_FOREACH(candidates, cell, label)
		if (tokens_within(tokens, label))
			hits->push(cell);

	return hits;
}

/**
 * @brief Finds the diagram labels an assignment names, and the alias that helped.
 *
 * @param assignment  Assignment.
 * @param candidates  Map of cell id to Strv * of label tokens.
 * @param aliases     Vector of StandardQuantityAlias *.
 * @param alias       Receives the tokens of the alias that matched, NULL when none did.
 * @return The cell ids named; empty when none.
 */

static Strv *match_assignment(const StandardSubfieldAssignment *assignment,
		const Map *candidates, const Vec *aliases,
		Strv **alias)
{
	Strv *direct = hits_of(assignment->normalized, candidates);
	size_t i;

	*alias = NULL;

	if (direct->len)
		return direct;

	for (i = 0; aliases && i < aliases->len; i++) {
		const StandardQuantityAlias *entry = static_cast<const StandardQuantityAlias*>(aliases->items[i]);

		if (Strv::eq(entry->normalized, assignment->normalized)) {
			Strv *found = hits_of(entry->means, candidates);

			if (found->len) {
				*alias = entry->normalized;

				return found;
			}
		}
	}

	return Strv::create();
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

/** @brief A label that states a 16-bit physical half outright. */

struct explicit_cell {
	sp_val *cell;
	int64_t high;
	int64_t low;
};

/** @brief The packed cells found in one word, keyed by the word's text form. */

struct word_group {
	sp_val *word;           /**< Int, or NULL for no word. */
	sp_val *cells;          /**< List of cells declaring 15..0. */
};

/**
 * @brief Gives the word a cell is associated with.
 *
 * @param associations  Dict of cell id to word number.
 * @param cell          Cell dict.
 * @param word          Receives the word number, NULL when there is none.
 * @return true on success; false with KeyError pending.
 * @exception KeyError when the cell has no "cell_id".
 */

static bool word_of(const sp_val *associations, const sp_val *cell, sp_val **word)
{
	sp_val *id = req(cell, "cell_id");

	if (sp_err())
		return false;

	*word = spv_get(associations, spv_to_str(id));

	return true;
}

/**
 * @brief Orders two words by their text form, as a sort keyed on str() does.
 *
 * @param a    First sp_val *.
 * @param b    Second sp_val *.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int word_text_cmp(const void *a, const void *b, void *ctx)
{
	(void)ctx;

	return strcmp(spv_to_str(static_cast<const sp_val*>(a)), spv_to_str(static_cast<const sp_val*>(b)));
}

/**
 * @brief Builds a refusal note: the common keys plus a reason and a detail.
 *
 * @param note    Dict of the keys every refusal of this word carries.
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

/** @brief The assignment chosen for a cell and the alias that matched it. */

struct choice {
	const StandardSubfieldAssignment *assignment;
	Strv *alias;
};

/**
 * @brief Projects a word's two packed quantities, or says why it cannot be done.
 *
 * The diagram supplies the pair; the prose supplies the halves. Both must be
 * unambiguous, and a physical range the label states outright always wins.
 *
 * @param bitfield      Bitfield candidate payload (dict); "bit_labels" is read.
 * @param table         Table payload (dict) with its "rows" and their "cells".
 * @param units         Vector of StandardDocumentUnit *.
 * @param associations  Dict of cell id to word number (int or None).
 * @param section       Section whose rules apply.
 * @param word_width    Width of one word; STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH by default.
 * @param refusals      Receives a list of dicts ("word_index", "cell_ids", "reason",
 *                      "detail"); may be NULL when not wanted.
 * @return Map of cell id to StandardPackedSlot *; NULL with a pending error
 *         on failure.
 * @exception KeyError when the table, a row, a cell or a bit label lacks a required key.
 */

Map *StandardSubfieldAssignment::packed_slot_projection(const sp_val *bitfield,
								  const sp_val *table,
								  const Vec *units,
								  const sp_val *associations,
								  const char *section,
								  int64_t word_width,
								  sp_val **refusals_out)
{
	Map *projected = Map::create();
	Map *by_word = Map::create();	/* str(word) -> struct word_group */
	Vec *stated_elsewhere = Vec::create();	/* struct explicit_cell */
	Vec *section_assignments, *section_aliases;
	RangeContext *context = RangeContext::create();
	sp_val *refusals = spv_list(), *labels = spv_list(), *bit_labels, *rows, *words;
	size_t i, r, c, w;

	if (refusals_out)
		*refusals_out = refusals;

	bit_labels = spv_get(bitfield, "bit_labels");

	for (i = 0; i < seq_len(bit_labels); i++) {
		int64_t value = int_of(req(spv_at(bit_labels, (int64_t)i), "value"));

		if (sp_err())
			return NULL;

		spv_append(labels, spv_int(value));
	}

	context->in_bitfield_region = true;
	context->ruler_labels = labels;
	context->word_width = word_width;

	/* The candidate pair: cells of one word whose labels both declare 15..0. */

	rows = req(table, "rows");

	if (sp_err())
		return NULL;

	for (r = 0; r < seq_len(rows); r++) {
		sp_val *cells = req(spv_at(rows, (int64_t)r), "cells");

		if (sp_err())
			return NULL;

		for (c = 0; c < seq_len(cells); c++) {
			sp_val *cell = spv_at(cells, (int64_t)c), *word;
			char *text = const_cast<char*>(spv_has(cell, "text") ?
				     sp_strip(spv_to_str(spv_get(cell, "text"))) : "");
			Vec *ranges;
			ParsedBitRange *found;
			int64_t width;

			if (!spv_truthy(spv_get(cell, "semantic")) || sp_empty(text))
				continue;

			ranges = standard_stated_range_accepted_ranges(text, context);

			if (ranges->len != 1)
				continue;

			found = static_cast<ParsedBitRange*>(ranges->items[0]);
			width = found->high_bit - found->low_bit + 1;

			if (found->high_bit == standard_subfield_assignment_declared_range[0] &&
			    found->low_bit == standard_subfield_assignment_declared_range[1]) {
				struct word_group *group;
				char *key;

				if (!word_of(associations, cell, &word))
					return NULL;

				key = spv_repr(word);
				group = static_cast<struct word_group*>(by_word->get(key));

				if (!group) {
					group = SP_NEW(struct word_group);
					group->word = word;
					group->cells = spv_list();
					by_word->set(key, group);
				}

				spv_append(group->cells, cell);
			} else if (width == STANDARD_SUBFIELD_ASSIGNMENT_PACKED_WIDTH) {
				/*
				 * A 16-bit quantity that names its physical half
				 * outright. It needs no projection, and it is the
				 * stronger authority if a rule ever disagrees with it.
				 */

				struct explicit_cell *entry = SP_NEW(struct explicit_cell);

				entry->cell = cell;
				entry->high = found->high_bit;
				entry->low = found->low_bit;
				stated_elsewhere->push(entry);
			}
		}
	}

	section_assignments = StandardSubfieldAssignment::subfield_assignments(units, section,
										 &section_aliases);

	/* Every word either kind of cell names, each once, ordered by its text form. */

	words = spv_list();

	{
		const char *key;
		struct word_group *group;

		SP_MAP_FOREACH(by_word, key, group) {
			(void)key;

			if (!spv_contains(words, group->word))
				spv_append(words, group->word);
		}
	}

	for (i = 0; i < stated_elsewhere->len; i++) {
		sp_val *word;

		if (!word_of(associations,
			     SP_VEC_AT(struct explicit_cell, stated_elsewhere, i)->cell, &word))
			return NULL;

		if (!spv_contains(words, word))
			spv_append(words, word);
	}

	spv_sort(words, word_text_cmp, NULL);

	for (w = 0; w < spv_len(words); w++) {
		sp_val *word = spv_at(words, (int64_t)w), *cells, *note;
		struct word_group *group;
		Vec *explicit_ = Vec::create(), *found, *aliases;
		Map *names = Map::create();	/* cell id -> Strv * */
		Map *chosen = Map::create();	/* cell id -> struct choice */
		Strv *ids = Strv::create(), *chosen_ids;
		const char *cross_reference = NULL, *reference = NULL, *group_id;
		bool conflict = false, failed = false, distinct;
		sp_val *members;
		size_t k;

		if (spv_is_none(word))
			continue;

		group = static_cast<struct word_group*>(by_word->get(spv_repr(word)));
		cells = group ? group->cells : spv_list();

		for (k = 0; k < stated_elsewhere->len; k++) {
			struct explicit_cell *entry = static_cast<struct explicit_cell*>(stated_elsewhere->items[k]);
			sp_val *other;

			if (!word_of(associations, entry->cell, &other))
				return NULL;

			if (spv_eq(other, word))
				explicit_->push(entry);
		}

		for (k = 0; k < spv_len(cells); k++) {
			sp_val *id = req(spv_at(cells, (int64_t)k), "cell_id");

			if (sp_err())
				return NULL;

			ids->push(spv_to_str(id));
		}

		note = spv_dict_of("word_index", spv_copy(word),
				   "cell_ids", spv_from_strv(ids->sorted()), NULL);

		/*
		 * A rule that puts a quantity in a half the label itself
		 * contradicts is a disagreement in the document, and is never
		 * resolved by preferring one of them silently.
		 */

		for (k = 0; k < explicit_->len; k++) {
			struct explicit_cell *entry = static_cast<struct explicit_cell*>(explicit_->items[k]);
			Strv *tokens;
			sp_val *text = req(entry->cell, "text");
			size_t a;

			if (sp_err())
				return NULL;

			tokens = StandardSubfieldAssignment::normalize_quantity(spv_to_str(text));

			for (a = 0; a < section_assignments->len; a++) {
				const StandardSubfieldAssignment *assignment =
					static_cast<const StandardSubfieldAssignment*>(section_assignments->items[a]);
				int64_t msb, lsb;

				if (!tokens_within(assignment->normalized, tokens))
					continue;

				packing_slot_bits(assignment->slot, &msb, &lsb);

				if (entry->high != msb || entry->low != lsb) {
					spv_append(refusals, refusal(note,
						STANDARD_SUBFIELD_ASSIGNMENT_STATED_RANGE_CONFLICT,
						sp_fmt("%s states bits %lld..%lld and a rule "
						       "assigns it to %s", sp_repr(assignment->name),
						       (long long)entry->high, (long long)entry->low,
						       packing_slot_str(assignment->slot))));
					break;
				}
			}
		}

		for (k = 0; k < spv_len(refusals); k++) {
			sp_val *item = spv_at(refusals, (int64_t)k);

			if (sp_streq(spv_get_str(item, "reason"),
				     STANDARD_SUBFIELD_ASSIGNMENT_STATED_RANGE_CONFLICT) &&
			    spv_eq(spv_get(item, "word_index"), word))
				conflict = true;
		}

		if (conflict)
			continue;

		if (spv_len(cells) < STANDARD_SUBFIELD_ASSIGNMENT_PACKED_MEMBERS)
			continue;

		if (spv_len(cells) != STANDARD_SUBFIELD_ASSIGNMENT_PACKED_MEMBERS) {
			spv_append(refusals, refusal(note,
				STANDARD_SUBFIELD_ASSIGNMENT_MEMBER_COUNT_UNSUPPORTED,
				sp_fmt("%zu quantities declare %lld..%lld in this word",
				       spv_len(cells),
				       (long long)standard_subfield_assignment_declared_range[0],
				       (long long)standard_subfield_assignment_declared_range[1])));
			continue;
		}

		if (explicit_->len) {
			spv_append(refusals, refusal(note,
				STANDARD_SUBFIELD_ASSIGNMENT_STATED_RANGE_CONFLICT,
				"a label of this word states its physical half outright"));
			continue;
		}

		for (k = 0; k < spv_len(cells); k++) {
			sp_val *cell = spv_at(cells, (int64_t)k);
			sp_val *text = req(cell, "text");

			if (sp_err())
				return NULL;

			names->set(ids->items[k],
				   StandardSubfieldAssignment::normalize_quantity(spv_to_str(text)));
		}

		{
			Vec *values = Map::values(names);
			size_t distinct_count = 0, x, y;

			for (x = 0; x < values->len; x++) {
				bool repeat = false;

				for (y = 0; y < x && !repeat; y++)
					repeat = Strv::eq(static_cast<const Strv*>(values->items[x]), static_cast<const Strv*>(values->items[y]));

				if (!repeat)
					distinct_count++;
			}

			distinct = distinct_count == STANDARD_SUBFIELD_ASSIGNMENT_PACKED_MEMBERS;
		}

		if (!distinct) {
			spv_append(refusals, refusal(note,
				STANDARD_SUBFIELD_ASSIGNMENT_AMBIGUOUS_NAME_MATCH,
				"the two quantities normalize alike"));
			continue;
		}

		found = section_assignments;
		aliases = section_aliases;

		if (found->len == 0) {
			Strv *others =
				StandardSubfieldAssignment::referenced_sections(units, section);

			for (k = 0; k < others->len; k++) {
				Vec *borrowed_aliases;
				Vec *borrowed =
					StandardSubfieldAssignment::subfield_assignments(units,
						others->items[k], &borrowed_aliases);

				if (borrowed->len) {
					found = borrowed;
					aliases = aliases->copy();
					aliases->extend(borrowed_aliases);
					cross_reference = others->items[k];
					reference = reference_source(units, section);
					break;
				}
			}
		}

		if (found->len == 0) {
			spv_append(refusals, refusal(note, STANDARD_SUBFIELD_ASSIGNMENT_NO_ASSIGNMENT,
				"no rule of this section assigns a quantity to a half of the "
				"word"));
			continue;
		}

		for (k = 0; k < found->len; k++) {
			const StandardSubfieldAssignment *assignment = static_cast<const StandardSubfieldAssignment*>(found->items[k]);
			Strv *alias;
			Strv *hits = match_assignment(assignment, names, aliases, &alias);
			struct choice *previous;

			if (hits->len == 0)
				continue;

			if (hits->len > 1) {
				spv_append(refusals, refusal(note,
					STANDARD_SUBFIELD_ASSIGNMENT_AMBIGUOUS_NAME_MATCH,
					sp_fmt("%s names %zu of the diagram's labels",
					       sp_repr(assignment->name), hits->len)));
				failed = true;
				break;
			}

			previous = static_cast<struct choice*>(chosen->get(hits->items[0]));

			if (previous && previous->assignment->slot != assignment->slot) {
				spv_append(refusals, refusal(note,
					STANDARD_SUBFIELD_ASSIGNMENT_SLOT_CONFLICT,
					sp_fmt("%s is assigned to both halves",
					       sp_repr(assignment->name))));
				failed = true;
				break;
			}

			if (!previous) {
				struct choice *choice = SP_NEW(struct choice);

				choice->assignment = assignment;
				choice->alias = alias;
				chosen->set(hits->items[0], choice);
			}
		}

		if (failed)
			continue;

		if (Map::get_len(chosen) != STANDARD_SUBFIELD_ASSIGNMENT_PACKED_MEMBERS) {
			spv_append(refusals, refusal(note,
				STANDARD_SUBFIELD_ASSIGNMENT_PARTIAL_ASSIGNMENT,
				sp_fmt("%zu of %d quantities are assigned a half",
				       Map::get_len(chosen),
				       STANDARD_SUBFIELD_ASSIGNMENT_PACKED_MEMBERS)));
			continue;
		}

		{
			bool has_high = false, has_low = false;
			const char *cell;
			struct choice *choice;

			SP_MAP_FOREACH(chosen, cell, choice) {
				(void)cell;

				if (choice->assignment->slot == PACKING_SLOT_HIGH_SLOT)
					has_high = true;
				else
					has_low = true;
			}

			if (!has_high || !has_low) {
				spv_append(refusals, refusal(note,
					STANDARD_SUBFIELD_ASSIGNMENT_SLOT_CONFLICT,
					"the assignments do not cover one high and one low half"));
				continue;
			}
		}

		chosen_ids = (Map::keys(chosen))->sorted();
		members = spv_list();

		for (k = 0; k < chosen_ids->len; k++) {
			struct choice *choice = static_cast<struct choice*>(chosen->get(chosen_ids->items[k]));

			spv_append(members, spv_list_of(2, spv_str(chosen_ids->items[k]),
				spv_str(packing_slot_str(choice->assignment->slot))));
		}

		group_id = packing_group_id(section, members);

		for (k = 0; k < chosen_ids->len; k++) {
			const char *cell_id = chosen_ids->items[k];
			struct choice *choice = static_cast<struct choice*>(chosen->get(cell_id));
			const StandardSubfieldAssignment *assignment = choice->assignment;
			StandardPackedSlot *slot = StandardPackedSlot::create();
			sp_val *cell = NULL;
			size_t x;

			for (x = 0; x < ids->len && !cell; x++)
				if (sp_streq(ids->items[x], cell_id))
					cell = spv_at(cells, (int64_t)x);

			slot->cell_id = cell_id;
			slot->label = sp_strip(spv_to_str(spv_get(cell, "text")));
			slot->word_index = word;
			slot->slot = assignment->slot;
			packing_slot_bits(assignment->slot, &slot->msb, &slot->lsb);
			slot->declared_msb = standard_subfield_assignment_declared_range[0];
			slot->declared_lsb = standard_subfield_assignment_declared_range[1];
			slot->value_width = STANDARD_SUBFIELD_ASSIGNMENT_PACKED_WIDTH;
			slot->packing_group_id = group_id;
			slot->authority = STANDARD_SUBFIELD_ASSIGNMENT_NORMATIVE_SUBFIELD_ASSIGNMENT;
			slot->source_id = assignment->source_id;
			slot->section = assignment->section;
			slot->form = assignment_form_str(assignment->form);
			slot->cross_reference = cross_reference;
			slot->reference_source_id = reference;
			slot->alias_of = choice->alias;
			projected->set(cell_id, slot);
		}
	}

	return projected;
}
