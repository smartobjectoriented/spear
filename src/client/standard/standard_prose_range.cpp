/* SPDX-License-Identifier: Apache-2.0 */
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

const struct sp_set *standard_prose_range_normative_modalities(void)
{
	static struct sp_set *modalities;

	if (!modalities)
		modalities = sp_set_of("REQUIREMENT", NULL);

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
	char *value = sp_re_sub_p(SPACES, 0, " ", sp_lower(sp_strip(text)), 0);

	value = sp_re_sub_p(FIELD_NOUN, SP_RE_I, " ", value, 0);

	return sp_strip(sp_re_sub_p(SPACES, 0, " ", sp_re_sub_p(PUNCTUATION, 0, " ", value, 0),
				    0));
}

/**
 * @brief Splits a text into its numbered statements, so a range cannot cross rules.
 *
 * @param text  Text of one unit.
 * @return Vector of struct standard_prose_range_statement *, empty pieces left out.
 */

struct sp_vec *standard_prose_range_normative_statements(const char *text)
{
	char *flat = sp_re_sub_p(SPACES, 0, " ", sp_strip(text ? text : ""), 0);
	struct sp_strv *parts = sp_re_split_p(STATEMENT, 0, flat, 0);
	struct sp_vec *statements = sp_vec_new();
	size_t i;

	for (i = 0; parts && i < parts->len; i++) {
		char *part = sp_strip(parts->items[i]);
		struct standard_prose_range_statement *statement;

		if (sp_empty(part))
			continue;

		statement = SP_NEW(struct standard_prose_range_statement);
		statement->index = (int64_t)i;
		statement->text = part;
		sp_vec_push(statements, statement);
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
	struct sp_match *match = sp_re_search_p(ORDINAL_WORD, SP_RE_I, statement);
	sp_val *ordered = spv_list();
	size_t position = 0, i, n;

	if (!match)
		return NULL;

	while (sp_match_start(match, position + 1) < 0)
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

struct standard_normative_range_link *standard_normative_range_link_new(void)
{
	struct standard_normative_range_link *self =
		SP_NEW(struct standard_normative_range_link);

	self->candidate_id = "";
	self->target_cell_id = "";
	self->target_label = "";
	self->normalized_name = "";
	self->quoted_name = "";
	self->requirement_source_id = "";
	self->range_text = "";
	self->warnings = sp_strv_new();
	self->link_fingerprint = "";

	return self;
}

/**
 * @brief Whether a link may position its field.
 *
 * @param self  Link.
 * @return true when linked and free of warnings.
 */

bool standard_normative_range_link_usable(const struct standard_normative_range_link *self)
{
	return self->status == LINK_STATUS_LINKED && self->warnings->len == 0;
}

/**
 * @brief Serializes a link.
 *
 * @param self  Link.
 * @return A dict with one key per field, enums as their names, warnings as a list.
 */

sp_val *standard_normative_range_link_to_val(const struct standard_normative_range_link *self)
{
	sp_val *value = spv_dict();

	spv_set_str(value, "candidate_id", self->candidate_id);
	spv_set_str(value, "target_cell_id", self->target_cell_id);
	spv_set_str(value, "target_label", self->target_label);
	spv_set_str(value, "normalized_name", self->normalized_name);
	spv_set_str(value, "quoted_name", self->quoted_name);
	spv_set_str(value, "requirement_source_id", self->requirement_source_id);
	spv_set_int(value, "statement_index", self->statement_index);
	spv_set_str(value, "range_text", self->range_text);
	spv_set_int(value, "high_bit", self->high_bit);
	spv_set_int(value, "low_bit", self->low_bit);
	spv_set_int(value, "width", self->width);
	spv_set(value, "word_index", spv_copy(self->word_index));
	spv_set(value, "ordinal_word_index", spv_copy(self->ordinal_word_index));
	spv_set_str(value, "match_method", match_method_str(self->match_method));
	spv_set_str(value, "status", link_status_str(self->status));
	spv_set(value, "warnings", spv_from_strv(self->warnings));
	spv_set_str(value, "link_fingerprint", self->link_fingerprint);

	return value;
}

/**
 * @brief Computes the fingerprint that names a link in a review.
 *
 * @param link  Link whose facts are bound.
 * @return "lnk-" followed by 16 hex digits.
 */

static char *fingerprint(const struct standard_normative_range_link *link)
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

struct prose_field_target *prose_field_target_new(void)
{
	struct prose_field_target *self = SP_NEW(struct prose_field_target);

	self->cell_id = "";
	self->label = "";
	self->source_ids = sp_strv_new();
	self->provenance = "";

	return self;
}

/**
 * @brief Orders links by the cell they position.
 *
 * @param a    First struct standard_normative_range_link *.
 * @param b    Second struct standard_normative_range_link *.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as the first cell id sorts before, with or after.
 */

static int link_cell_cmp(const void *a, const void *b, void *ctx)
{
	(void)ctx;

	return strcmp(((const struct standard_normative_range_link *)a)->target_cell_id,
		      ((const struct standard_normative_range_link *)b)->target_cell_id);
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
 * @param targets        Vector of struct prose_field_target *.
 * @param units          Vector of struct standard_document_unit *.
 * @param candidate_id   Identifier of the bitfield candidate the targets belong to.
 * @param sections       Sections the diagram cites; NULL or empty accepts any section.
 * @param diagram_words  List of int: the word numbers the diagram shows.
 * @param word_width     Width of one word; STANDARD_STATED_RANGE_DEFAULT_WORD_WIDTH by default.
 * @param refused        Receives a vector of struct standard_normative_range_link *, the
 *                       refusals; may be NULL when not wanted.
 * @return Vector of struct standard_normative_range_link *, the settled links ordered
 *         by target cell.
 */

struct sp_vec *standard_prose_range_normative_range_links(const struct sp_vec *targets,
		const struct sp_vec *units, const char *candidate_id,
		const struct sp_set *sections, const sp_val *diagram_words,
		int64_t word_width, struct sp_vec **refused_out)
{
	struct sp_map *by_name = sp_map_new();	/* name -> struct sp_vec of targets */
	struct sp_map *proposals = sp_map_new();	/* cell id -> struct sp_vec of links */
	struct sp_vec *linked = sp_vec_new(), *refused = sp_vec_new(), *settled = sp_vec_new();
	struct sp_set *keep = sp_set_new();
	struct range_context *context = range_context_new();
	const char *cell_id;
	struct sp_vec *group;
	size_t t, u, s, i;

	for (t = 0; targets && t < targets->len; t++) {
		struct prose_field_target *target = static_cast<struct prose_field_target*>(targets->items[t]);
		char *name = standard_prose_range_normalize_field_name(target->label);

		sp_vec_push(static_cast<struct sp_vec*>(sp_map_setdefault(by_name, name, sp_vec_new())), target);
	}

	context->in_bitfield_region = true;
	context->word_width = word_width;

	for (u = 0; units && u < units->len; u++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[u]);
		const char *modality = standard_content_type_str(unit->content_type);
		const char *section = unit->section;
		const char *source_id = unit->source_id ? unit->source_id : "";
		struct sp_vec *statements = standard_prose_range_normative_statements(unit->text);

		for (s = 0; s < statements->len; s++) {
			struct standard_prose_range_statement *statement = static_cast<struct standard_prose_range_statement*>(statements->items[s]);
			struct sp_vec *parsed = standard_stated_range_parse_stated_ranges(
				statement->text, context);
			struct sp_vec *ranges = sp_vec_new(), *matches;
			struct sp_strv *names, *reasons = sp_strv_new();
			struct standard_normative_range_link *link;
			struct prose_field_target *target;
			struct parsed_bit_range *first;
			const char *name;
			sp_val *ordinal;

			for (i = 0; i < parsed->len; i++)
				if (SP_VEC_AT(struct parsed_bit_range, parsed, i)->high_bit <
				    word_width)
					sp_vec_push(ranges, parsed->items[i]);

			if (ranges->len == 0)
				continue;

			names = sp_re_findall_p(QUOTED_NAME, 0, statement->text);

			if (!sp_set_has(standard_prose_range_normative_modalities(), modality))
				sp_strv_push(reasons, STANDARD_PROSE_RANGE_NOT_NORMATIVE);

			if (sp_empty(source_id))
				sp_strv_push(reasons, STANDARD_PROSE_RANGE_NO_CANONICAL_PROVENANCE);

			if (ranges->len > 1)
				sp_strv_push(reasons,
					     STANDARD_PROSE_RANGE_MULTIPLE_RANGES_IN_STATEMENT);

			if (names->len == 0)
				sp_strv_push(reasons, STANDARD_PROSE_RANGE_NO_QUOTED_FIELD_NAME);
			else if (names->len > 1)
				sp_strv_push(reasons,
					     STANDARD_PROSE_RANGE_MULTIPLE_NAMES_IN_STATEMENT);

			if (sections && sp_set_len(sections) > 0 &&
			    (!section || !sp_set_has(sections, section)))
				sp_strv_push(reasons, STANDARD_PROSE_RANGE_SECTION_MISMATCH);

			name = names->len ?
			       standard_prose_range_normalize_field_name(names->items[0]) : "";

			if (names->len && sp_cplen(name) < MIN_NAME_CHARS)
				sp_strv_push(reasons, STANDARD_PROSE_RANGE_NAME_TOO_SHORT);

			matches = NULL;

			if (!sp_empty(name))
				matches = static_cast<struct sp_vec*>(sp_map_get(by_name, name));

			if (!matches)
				matches = sp_vec_new();

			if (!sp_empty(name) && matches->len == 0)
				sp_strv_push(reasons, STANDARD_PROSE_RANGE_NAME_MATCHES_NO_FIELD);
			else if (matches->len > 1)
				sp_strv_push(reasons, STANDARD_PROSE_RANGE_NAME_AMBIGUOUS);

			ordinal = standard_prose_range_ordinal_word(statement->text,
								    diagram_words);
			target = static_cast<struct prose_field_target*>(matches->len == 1 ? matches->items[0] : NULL);

			if (!ordinal)
				sp_strv_push(reasons,
					     STANDARD_PROSE_RANGE_PROSE_RANGE_WORD_UNRESOLVED);
			else if (target && !same_word(target->word_index, ordinal))
				sp_strv_push(reasons,
					     STANDARD_PROSE_RANGE_PROSE_RANGE_WORD_UNRESOLVED);

			first = static_cast<struct parsed_bit_range*>(ranges->items[0]);

			if (first->high_bit >= word_width)
				sp_strv_push(reasons, STANDARD_PROSE_RANGE_RANGE_EXCEEDS_WORD_WIDTH);

			link = standard_normative_range_link_new();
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
			link->warnings = sp_strv_unique(reasons);
			link->link_fingerprint = fingerprint(link);
			sp_vec_push(reasons->len ? refused : linked, link);

			if (reasons->len == 0)
				sp_vec_push(static_cast<struct sp_vec*>(sp_map_setdefault(proposals, link->target_cell_id,
							      sp_vec_new())),
					    link);
		}
	}

	/* A field two rules position differently is a field this cannot settle. */

	SP_MAP_FOREACH(proposals, cell_id, group) {
		struct standard_normative_range_link *head;
		bool same = true;

		(void)cell_id;
		head = static_cast<struct standard_normative_range_link*>(group->items[0]);

		for (i = 1; i < group->len; i++) {
			struct standard_normative_range_link *item = static_cast<struct standard_normative_range_link*>(group->items[i]);

			if (item->high_bit != head->high_bit || item->low_bit != head->low_bit)
				same = false;
		}

		if (same) {
			sp_vec_push(settled, head);
			continue;
		}

		for (i = 0; i < group->len; i++) {
			struct standard_normative_range_link *copy =
				standard_normative_range_link_new();

			*copy = *SP_VEC_AT(struct standard_normative_range_link, group, i);
			copy->status = LINK_STATUS_REJECTED;
			copy->warnings =
				sp_strv_of(STANDARD_PROSE_RANGE_COMPETING_NORMATIVE_RANGES, NULL);
			sp_vec_push(refused, copy);
		}
	}

	for (i = 0; i < settled->len; i++)
		sp_set_add(keep, SP_VEC_AT(struct standard_normative_range_link, settled,
					   i)->link_fingerprint);

	for (i = 0; i < linked->len; i++)
		if (!sp_set_has(keep, SP_VEC_AT(struct standard_normative_range_link, linked,
						i)->link_fingerprint))
			sp_vec_push(refused, linked->items[i]);

	sp_vec_sort(settled, link_cell_cmp, NULL);

	if (refused_out)
		*refused_out = refused;

	return settled;
}

/**
 * @brief Creates a reviewed link with the defaults: empty strings, no word, role "FIELD".
 *
 * Fill the fields, then call standard_reviewed_link_post_init().
 *
 * @return The reviewed link, not yet validated.
 */

struct standard_reviewed_link *standard_reviewed_link_new(void)
{
	struct standard_reviewed_link *self = SP_NEW(struct standard_reviewed_link);

	self->link_fingerprint = "";
	self->target_cell_id = "";
	self->normative_source_id = "";
	self->role = "FIELD";

	return self;
}

/**
 * @brief Validates a filled reviewed link.
 *
 * @param self  Reviewed link.
 * @return 0 when valid; -1 with a pending error otherwise.
 * @exception ProseRangeError when the fingerprint is not "lnk-" and 16 hex digits, the
 *            field or source is missing, the role is unknown or the range is inverted.
 */

int standard_reviewed_link_post_init(const struct standard_reviewed_link *self)
{
	if (!sp_re_fullmatch_p(FINGERPRINT, 0, self->link_fingerprint)) {
		sp_raise(&ProseRangeError, "malformed normative link fingerprint");

		return -1;
	}

	if (sp_empty(self->target_cell_id) || sp_empty(self->normative_source_id)) {
		sp_raise(&ProseRangeError, "a reviewed link must name its field and source");

		return -1;
	}

	if (!sp_streq(self->role, "FIELD") && !sp_streq(self->role, "RESERVED")) {
		sp_raise(&ProseRangeError, "a linked field cannot be %s", sp_repr(self->role));

		return -1;
	}

	if (self->high_bit < self->low_bit) {
		sp_raise(&ProseRangeError, "reviewed link range is inverted");

		return -1;
	}

	return 0;
}

/**
 * @brief Gives exactly the facts the reviewer saw, in a form that can be compared.
 *
 * @param self  Reviewed link.
 * @return A list: fingerprint, target cell, source, high bit, low bit, word index.
 */

sp_val *standard_reviewed_link_bound(const struct standard_reviewed_link *self)
{
	return spv_list_of(6, spv_str(self->link_fingerprint), spv_str(self->target_cell_id),
			   spv_str(self->normative_source_id), spv_int(self->high_bit),
			   spv_int(self->low_bit), spv_copy(self->word_index));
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

struct standard_reviewed_link *standard_reviewed_link_of(
		const struct standard_normative_range_link *link, bool accepted,
		const char *role)
{
	struct standard_reviewed_link *self = standard_reviewed_link_new();

	self->link_fingerprint = link->link_fingerprint;
	self->target_cell_id = link->target_cell_id;
	self->normative_source_id = link->requirement_source_id;
	self->high_bit = link->high_bit;
	self->low_bit = link->low_bit;
	self->word_index = spv_is_none(link->word_index) ? NULL : link->word_index;
	self->accepted = accepted;
	self->role = role ? role : "FIELD";

	if (standard_reviewed_link_post_init(self) < 0)
		return NULL;

	return self;
}

/**
 * @brief Whether a decision was taken on exactly the facts a link carries now.
 *
 * @param self  Reviewed link.
 * @param link  Link as it stands.
 * @return true when the bound facts are equal; false with a pending error on failure.
 * @exception ProseRangeError when the link's facts do not make a valid reviewed link.
 */

bool standard_reviewed_link_matches(const struct standard_reviewed_link *self,
		const struct standard_normative_range_link *link)
{
	struct standard_reviewed_link *other =
		standard_reviewed_link_of(link, self->accepted, self->role);

	if (!other)
		return false;

	return spv_eq(standard_reviewed_link_bound(self), standard_reviewed_link_bound(other));
}

/**
 * @brief Serializes a reviewed link.
 *
 * @param self  Reviewed link.
 * @return A dict with one key per field.
 */

sp_val *standard_reviewed_link_to_val(const struct standard_reviewed_link *self)
{
	sp_val *value = spv_dict();

	spv_set_str(value, "link_fingerprint", self->link_fingerprint);
	spv_set_str(value, "target_cell_id", self->target_cell_id);
	spv_set_str(value, "normative_source_id", self->normative_source_id);
	spv_set_int(value, "high_bit", self->high_bit);
	spv_set_int(value, "low_bit", self->low_bit);
	spv_set(value, "word_index", spv_copy(self->word_index));
	spv_set_bool(value, "accepted", self->accepted);
	spv_set_str(value, "role", self->role);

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
 * @param raw  Dict written by standard_reviewed_link_to_val(); "role" may be absent.
 * @return The reviewed link; NULL with a pending error on failure.
 * @exception ProseRangeError when a key is missing, a value has the wrong type or the
 *            link does not validate.
 */

struct standard_reviewed_link *standard_reviewed_link_from_val(const sp_val *raw)
{
	struct standard_reviewed_link *self = standard_reviewed_link_new();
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

	if (standard_reviewed_link_post_init(self) < 0)
		return NULL;

	return self;
}
