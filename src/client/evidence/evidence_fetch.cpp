/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Normative facts a fetched source unit states outright.
 *
 * A numbered requirement is split out by the repository's own statement
 * splitter, then a closed set of clause patterns anchored on the normative
 * verb is matched against it. A statement that fits no pattern yields
 * nothing; there is no fallback reading.
 */

#include <client/evidence/evidence_fetch.h>

#include <common/sp_re.h>
#include <client/standard/standard_prose_range.h>
#include <client/standard/standard_stated_range.h>

#define STATEMENT_HEAD                                                               \
	"^(Rule|Requirement|Recommendation|Permission|Observation|Suggestion)\\s+" \
	"(\\d+(?:\\.\\d+)*-\\d+)\\s*:\\s*(.*)$"

/*
 * The document writes its counts as words as often as as digits; the words
 * are tried longest first. This is the whole vocabulary accepted.
 */

#define NUMBER                                                                         \
	"(?:\\d{1,4}|twenty-four|thirty-two|sixty-four|thirteen|fourteen|fifteen|sixteen|" \
	"eleven|twelve|twenty|three|seven|eight|zero|four|five|nine|one|two|six|ten)"

/*
 * A subject is a determiner-led name of at most five words, each of which
 * starts a word the document capitalised. That is what separates "The
 * Primary Value shall begin" from a sentence whose subject is a clause.
 */

#define SUBJECT "[A-Z][A-Za-z0-9]*(?:[ \\-][A-Za-z0-9]+){0,4}"

/* The closed set of clause patterns; nothing outside it is read. */

#define OFFSET \
	"\\bThe\\s+(" SUBJECT ")\\s+shall\\s+begin\\s+at\\s+octet\\s+offset\\s+(" NUMBER ")\\b"
#define WORD_INDEX \
	"\\bThe\\s+(" SUBJECT ")\\s+shall\\s+be\\s+carried\\s+in\\s+word\\s+(" NUMBER ")\\b"
#define BIT_RANGE                                                  \
	"\\bThe\\s+(" SUBJECT ")\\s+shall\\s+occupy\\s+bits\\s+(\\d{1,2})\\s*" \
	"(?:\\.\\.|-|\xE2\x80\x93|:|through|to)\\s*(\\d{1,2})\\b"
#define RECORD_OCTETS "\\ba[n]?\\s+(" NUMBER ")-octet\\s+record\\b"
#define RECORD_WORDS "\\bshall\\s+consist\\s+of\\s+(" NUMBER ")\\s+(\\d{1,3})-bit\\s+words\\b"
#define SUBJECT_HEAD "^The\\s+(" SUBJECT ")\\s+shall\\b"

/* Members the statement enumerates, and the size it gives all of them at once. */

#define MEMBER_PAIR \
	"\\b(?:carrying|carry|carries)\\s+the\\s+(" SUBJECT ")\\s+and\\s+the\\s+(" SUBJECT ")\\b"
#define EACH_OCTETS "\\beach\\s+(" NUMBER ")\\s+octets\\b"

/*
 * A length given to a region the statement declines to place. The label is
 * the document's own word for it, and it stays unpositioned.
 */

#define RESERVED_OCTETS "\\b(" NUMBER ")\\s+octets\\s+reserved\\b"
#define RESERVED_LABEL "Reserved"

/**
 * @brief Gives the modalities that require rather than describe.
 *
 * @return The shared set ("Rule", "Requirement"), never modified.
 */

const struct sp_set *evidence_fetch_normative_modalities(void)
{
	static struct sp_set *modalities;

	if (!modalities)
		modalities = sp_set_of("Rule", "Requirement", NULL);

	return modalities;
}

/**
 * @brief Reads a count the document wrote as digits or as a word.
 *
 * @param text  The count; NULL reads as "". Case and surrounding blanks are ignored.
 * @return The count as an int value; NULL when the text is neither digits nor
 *         one of the accepted number words.
 */

sp_val *evidence_fetch_number(const char *text)
{
	static const char *const words[] = {
		"zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine",
		"ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen",
		"twenty", "twenty-four", "thirty-two", "sixty-four",
	};
	static const int64_t values[] = {
		0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 20, 24, 32, 64,
	};
	const char *value = sp_lower(sp_strip(sp_or(text, "")));
	int64_t parsed;
	size_t i;

	if (sp_isdigit(value) && sp_parse_int(value, &parsed))
		return spv_int(parsed);

	for (i = 0; i < SP_ARRAY_LEN(words); i++) {
		if (sp_streq(value, words[i]))
			return spv_int(values[i]);
	}

	return NULL;
}

/**
 * @brief Gives the key two spellings of a label share.
 *
 * @param label  The label; NULL reads as "".
 * @return The label in lower case, letters and digits only.
 */

static char *key_of(const char *label)
{
	return sp_re_sub_p("[^a-z0-9]+", 0, "", sp_lower(sp_or(label, "")), 0);
}

/**
 * @brief Creates a fact with none of its numeric fields set.
 *
 * @param fact_class  One of the EVIDENCE_FETCH_ fact classes.
 * @param label       The subject.
 * @param source_id   Source unit the statement was read from.
 * @param section     Section of that unit.
 * @param page        Page of that unit; may be NULL.
 * @param statement   Identifier of the numbered statement.
 * @param span        The matched text.
 * @return The fact.
 */

struct normative_fact *normative_fact_new(const char *fact_class, const char *label,
					  const char *source_id, const char *section, sp_val *page,
					  const char *statement, const char *span)
{
	struct normative_fact *self = SP_NEW(struct normative_fact);

	self->fact_class = fact_class;
	self->label = label;
	self->source_id = source_id;
	self->section = section;
	self->page = page;
	self->statement = statement;
	self->span = span;

	return self;
}

/**
 * @brief Gives the key two spellings of the same label share.
 *
 * @param self  The fact.
 * @return The label in lower case with everything but letters and digits removed.
 */

char *normative_fact_key(const struct normative_fact *self)
{
	return key_of(self->label);
}

/**
 * @brief Gives where the fact was stated.
 *
 * @param self  The fact.
 * @return A dict with "source_id", "section", "page", "statement" and "span".
 */

sp_val *normative_fact_provenance(const struct normative_fact *self)
{
	return spv_dict_of("source_id", spv_str(self->source_id),
			   "section", spv_str(self->section),
			   "page", self->page,
			   "statement", spv_str(self->statement),
			   "span", spv_str(self->span), NULL);
}

/**
 * @brief Creates an origin with "" strings and no page.
 *
 * @return The origin.
 */

struct evidence_fetch_origin *evidence_fetch_origin_new(void)
{
	struct evidence_fetch_origin *self = SP_NEW(struct evidence_fetch_origin);

	self->source_id = "";
	self->section = "";
	self->page = NULL;

	return self;
}

/**
 * @brief Gives the fetched unit, in either shape standard.fetch returns.
 *
 * @param payload  The parsed result.
 * @return The unit; NULL when the payload carries none.
 */

static const sp_val *unit_of(const sp_val *payload)
{
	sp_val *unit;

	if (!spv_is_dict(payload))
		return NULL;

	unit = spv_get(payload, "unit");

	if (spv_is_dict(unit) && spv_truthy(spv_get(unit, "text")))
		return unit;

	if (spv_truthy(spv_get(payload, "text")) && spv_truthy(spv_get(payload, "source_id")))
		return payload;

	return NULL;
}

/**
 * @brief Gives a field of a unit as text, "" when it is missing or falsy.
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
 * @brief Appends one fact stated by the statement being read.
 *
 * @param found         The facts so far.
 * @param fact_class    One of the EVIDENCE_FETCH_ fact classes.
 * @param label         The subject as matched; surrounding spaces are trimmed.
 * @param span          The matched text.
 * @param origin        Where the statement came from.
 * @param statement_id  Identifier of the statement.
 * @return The new fact, for its numeric fields to be set.
 */

static struct normative_fact *add(struct sp_vec *found, const char *fact_class,
				  const char *label, const char *span,
				  const struct evidence_fetch_origin *origin,
				  const char *statement_id)
{
	struct normative_fact *fact = normative_fact_new(fact_class, sp_strip(label),
							 origin->source_id, origin->section,
							 origin->page, statement_id, span);

	sp_vec_push(found, fact);

	return fact;
}

/**
 * @brief Gives every fact one numbered requirement states, and nothing more.
 *
 * @param text          Body of the statement, without its numbered head.
 * @param origin        Where the statement came from.
 * @param statement_id  Identifier of the statement; "" by default.
 * @param modality      Its modality; a statement outside
 *                      evidence_fetch_normative_modalities() states no fact.
 * @return The facts (struct normative_fact *), in the order the patterns are tried.
 */

struct sp_vec *evidence_fetch_statement_facts(const char *text,
					      const struct evidence_fetch_origin *origin,
					      const char *statement_id, const char *modality)
{
	struct sp_vec *found = sp_vec_new();
	struct sp_match *subject, *members, *each;
	const char *container;
	struct sp_vec *matches;
	sp_val *value;
	size_t i;

	if (!modality || !sp_set_has(evidence_fetch_normative_modalities(), modality))
		return found;

	text = sp_or(text, "");
	statement_id = sp_or(statement_id, "");

	matches = sp_re_finditer_p(OFFSET, SP_RE_I, text);

	for (i = 0; i < matches->len; i++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[i]);

		value = evidence_fetch_number(sp_match_group(match, 2));

		if (value)
			add(found, EVIDENCE_FETCH_FIELD_OFFSET, sp_match_group(match, 1),
			    sp_match_group(match, 0), origin, statement_id)->offset = value;
	}

	matches = sp_re_finditer_p(WORD_INDEX, SP_RE_I, text);

	for (i = 0; i < matches->len; i++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[i]);

		value = evidence_fetch_number(sp_match_group(match, 2));

		if (value)
			add(found, EVIDENCE_FETCH_FIELD_WORD_INDEX, sp_match_group(match, 1),
			    sp_match_group(match, 0), origin, statement_id)->word_index = value;
	}

	matches = sp_re_finditer_p(BIT_RANGE, SP_RE_I, text);

	for (i = 0; i < matches->len; i++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[i]);
		int64_t high = sp_to_int(sp_match_group(match, 2));
		int64_t low = sp_to_int(sp_match_group(match, 3));
		struct normative_fact *fact;

		if (high >= low) {
			fact = add(found, EVIDENCE_FETCH_FIELD_RANGE, sp_match_group(match, 1),
				   sp_match_group(match, 0), origin, statement_id);
			fact->msb = spv_int(high);
			fact->lsb = spv_int(low);
		}
	}

	subject = sp_re_search_p(SUBJECT_HEAD, SP_RE_I, text);
	container = subject ? sp_match_group(subject, 1) : "";

	matches = sp_re_finditer_p(RECORD_OCTETS, SP_RE_I, text);

	for (i = 0; i < matches->len; i++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[i]);

		value = evidence_fetch_number(sp_match_group(match, 1));

		if (value && !sp_empty(container))
			add(found, EVIDENCE_FETCH_RECORD_LENGTH, container,
			    sp_match_group(match, 0), origin, statement_id)->octets = value;
	}

	matches = sp_re_finditer_p(RECORD_WORDS, SP_RE_I, text);

	for (i = 0; i < matches->len; i++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[i]);
		int64_t width = sp_to_int(sp_match_group(match, 2));
		struct normative_fact *fact;

		value = evidence_fetch_number(sp_match_group(match, 1));

		if (value && !sp_empty(container)) {
			fact = add(found, EVIDENCE_FETCH_RECORD_WORD_COUNT, container,
				   sp_match_group(match, 0), origin, statement_id);
			fact->words = value;
			fact->word_width = spv_int(width);
		}
	}

	/*
	 * "carrying the A and the B, each four octets" gives both members one
	 * size. The size is read only when the statement enumerates who it
	 * applies to.
	 */

	members = sp_re_search_p(MEMBER_PAIR, SP_RE_I, text);
	each = sp_re_search_p(EACH_OCTETS, SP_RE_I, text);

	if (members) {
		for (i = 1; i <= 2; i++) {
			const char *label = sp_match_group(members, i);

			add(found, EVIDENCE_FETCH_MEMBERSHIP, label, sp_match_group(members, 0),
			    origin, statement_id);

			if (each && evidence_fetch_number(sp_match_group(each, 1)))
				add(found, EVIDENCE_FETCH_FIELD_LENGTH, label, sp_match_group(each, 0),
				    origin, statement_id)->length =
					evidence_fetch_number(sp_match_group(each, 1));
		}
	}

	matches = sp_re_finditer_p(RESERVED_OCTETS, SP_RE_I, text);

	for (i = 0; i < matches->len; i++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[i]);

		value = evidence_fetch_number(sp_match_group(match, 1));

		if (value)
			add(found, EVIDENCE_FETCH_FIELD_LENGTH, RESERVED_LABEL,
			    sp_match_group(match, 0), origin, statement_id)->length = value;
	}

	return found;
}

/**
 * @brief Gives every normative fact a standard.fetch result states outright.
 *
 * @param payload  The tool's result, in either shape it returns: a dict with a
 *                 "unit", or the unit itself.
 * @return The facts (struct normative_fact *); empty when the payload carries
 *         no unit text.
 */

struct sp_vec *evidence_fetch_unit_facts(const sp_val *payload)
{
	const sp_val *unit = unit_of(payload);
	struct evidence_fetch_origin *origin;
	struct sp_vec *found = sp_vec_new();
	struct sp_vec *statements;
	size_t i;

	if (!unit)
		return found;

	origin = evidence_fetch_origin_new();
	origin->source_id = text_of(unit, "source_id");
	origin->section = text_of(unit, "section");
	origin->page = spv_get(unit, "page");
	statements = standard_prose_range_normative_statements(text_of(unit, "text"));

	for (i = 0; statements && i < statements->len; i++) {
		const struct standard_prose_range_statement *statement = static_cast<const struct standard_prose_range_statement*>(statements->items[i]);
		struct sp_match *head = sp_re_match_p(STATEMENT_HEAD, SP_RE_S, statement->text);

		if (!head)
			continue;

		sp_vec_extend(found, evidence_fetch_statement_facts(
					     sp_match_group(head, 3), origin,
					     sp_match_group(head, 2),
					     sp_capitalize(sp_match_group(head, 1))));
	}

	return found;
}

/**
 * @brief Gives the ranges a fetched diagram line prints beside a name.
 *
 * The repository's own stated-range parser decides what counts. A diagram
 * range is local to its word: it establishes a width, never a physical
 * position.
 *
 * @param payload  The tool's result, as for evidence_fetch_unit_facts().
 * @return The accepted ranges (struct parsed_bit_range *), in reading order.
 */

struct sp_vec *evidence_fetch_diagram_ranges(const sp_val *payload)
{
	const sp_val *unit = unit_of(payload);
	struct sp_vec *found = sp_vec_new();
	struct range_context *context;
	struct sp_vec *parsed;
	size_t i;

	if (!unit)
		return found;

	context = range_context_new();
	context->in_bitfield_region = true;
	parsed = standard_stated_range_parse_stated_ranges(text_of(unit, "text"), context);

	for (i = 0; parsed && i < parsed->len; i++) {
		struct parsed_bit_range *range = static_cast<struct parsed_bit_range*>(parsed->items[i]);

		if (range->status == RANGE_STATUS_ACCEPTED)
			sp_vec_push(found, range);
	}

	return found;
}
