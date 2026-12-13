/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a final answer may assert about a structure the evidence leaves open.
 *
 * "bits 31..16 are unclaimed by the established fields" follows from a stated
 * word width and a stated range; "the label Reserved occupies bits 31..16"
 * binds an unresolved normative label to a concrete range, which no evidence
 * establishes. The boundary is enforced on the finished answer, out of the
 * model's sight.
 */

#include <client/evidence/evidence_guard.h>

#include <stdlib.h>

#include <common/sp_re.h>

#include <client/evidence/evidence_fetch.h>
#include <client/evidence/structural_entailment.h>
#include <client/normative/normative_dimensions.h>
#include <client/standard/diagram_geometry.h>

/* A label bound to a range, in the three places an answer puts one. */

#define C_MEMBER                                                                          \
	"\\b(?:u?int\\d*_t|unsigned|signed|char|short|long)\\s+"                          \
	"([A-Za-z_]\\w*)\\s*:\\s*(\\d+)\\s*;"
#define LABEL_THEN_RANGE                                                                  \
	"([A-Za-z][\\w ,/\\-]{1,44}?)\\s*(?:\\||:|=|-|—)?\\s*"                            \
	"(?:occupies|occupy|spans?|covers?|at|is|are|in)?\\s*"                            \
	"\\(?\\s*bits?\\s*\\[?\\s*(\\d{1,2})\\s*(?:\\.\\.|:|-|–)\\s*(\\d{1,2})\\s*\\]?\\s*\\)?"
#define RANGE_THEN_LABEL                                                                  \
	"\\(?\\s*bits?\\s*\\[?\\s*(\\d{1,2})\\s*(?:\\.\\.|:|-|–)\\s*(\\d{1,2})\\s*\\]?\\s*\\)?" \
	"\\s*(?:are|is|shall be|=|:|->|→)?\\s*(?:the\\s+)?"                               \
	"([A-Za-z][\\w ,/\\-]{1,44}?)\\b"
#define WIDTH                                                                             \
	"([A-Za-z][\\w ,/\\-]{1,44}?)\\s*(?:is|has|:|=)?\\s*(\\d{1,3})\\s*bits?\\b"

/* A table row states the range bare, with no "bits" to key on. */

#define TABLE_ROW                                                                         \
	"^\\s*\\|\\s*([A-Za-z][^|\\n]{0,44}?)\\s*\\|"                                     \
	"[^|\\n]*?\\[?\\s*(\\d{1,2})\\s*(?:\\.\\.|:|-|–)\\s*"                             \
	"(\\d{1,2})\\s*\\]?[^|\\n]*(?:\\||$)"

/*
 * An octet position, in a serialized-layout table or a sentence. Bits and
 * octets are separate coordinate systems, so they are read separately and
 * never compared with each other. Every form is anchored on the unit word or
 * on "offset", so a bare pair of numbers never becomes a placement.
 */

#define VERB                                                                              \
	"occupies|occupy|spans?|covers?|fills?|filling|begins? at|"                       \
	"starts? at|sits? at|is at|located at|at|is|are|in|of"
#define UNIT "(?:octet|byte|position)s?"
#define RANGE_SEP "(?:\\.\\.|:|-|–|through|thru|to)"

#define OCTET_SENTENCE                                                                    \
	"([A-Za-z][\\w ,/()\\-]{1,44}?)\\s*(?:\\||:|=|-|—)?\\s*"                          \
	"(?:" VERB ")?\\s*(?:the\\s+)?(?:remaining\\s+|free\\s+|spare\\s+)?"              \
	"(?:range\\s+(?:from\\s+)?)?"                                                     \
	"\\(?\\s*(?:" UNIT "\\s*(?:offset\\s*)?|offset\\s+)\\[?\\s*(\\d{1,4})"            \
	"\\s*(?:" RANGE_SEP "\\s*(\\d{1,4}))?\\s*\\]?\\)?"

/* "... from offset 4 to 7", where the label sits further back. */

#define OCTET_FROM_TO                                                                     \
	"\\bfrom\\s+(?:" UNIT "\\s+)?(?:offset\\s+)?(\\d{1,4})\\s*"                       \
	"(?:" RANGE_SEP ")\\s*(\\d{1,4})"

/* "Reserved begins at offset 4 and has length 4" / "Reserved: offset 4, length 4" */

#define OCTET_OFFSET_LENGTH                                                               \
	"\\boffset\\s*[:=]?\\s*(\\d{1,4})\\b[^.\\n]{0,30}?"                               \
	"\\b(?:length|size|extent)\\s*(?:of\\s*)?[:=]?\\s*(\\d{1,4})\\b"

/*
 * Denial of a fact the evidence states. Only an explicit denial counts; an
 * answer that simply does not mention a field has not contradicted anything.
 * Which dimension a denial is about is decided by the shared resolver.
 */

#define DENIAL_ONLY                                                                       \
	"no defined|not defined|does not define|is not defined|are not defined|"          \
	"no word number|no bit range|no offset|does not establish|not established|"       \
	"does not specify|not specified|does not state|not stated|no structure|"          \
	"no approved structure|cannot be determined|is undefined|are undefined|"          \
	"no defined word|nothing is defined|does not assign|not assigned by the standard"

/* "occupies the upper half" places a field without printing a number. */

#define HALF_CLAIM                                                                        \
	"([A-Za-z][\\w ,/\\-]{1,44}?)\\s*(?:\\||:|=|-|—)?\\s*"                            \
	"(?:occupies|occupy|is|are|sits? in|lies? in|takes?|uses?)\\s*"                   \
	"(?:the\\s+)?(?:physical\\s+)?(upper|lower|high|low|most significant|"            \
	"least significant)\\s*(?:physical\\s+)?(?:half|16 bits|16)"

/*
 * Answers arrive as markdown, and emphasis between a name and its range
 * stops every label pattern. Underscore is deliberately absent: it also
 * holds "uint32_t reserved" together.
 */

#define EMPHASIS "[*`~]"

/* Words that describe a hole rather than name a normative field. */

static const char *const arithmetic[] = {
	"unclaimed", "unassigned", "unaccounted", "not claimed", "remaining", "remainder",
	"free", "undefined", "unspecified", "unresolved", "not established", "no stated",
	"gap", "unused by", "outside", "gap of", "left over", "leftover",
};

/* Structure-member names a model reaches for when it invents a region. */

static const char *const invented[] = {
	"reserved", "rsvd", "padding", "pad", "spare", "vendor", "reserved2", "unused", "filler",
};

static const char *const noise[] = {
	"word", "bit", "bits", "field", "fields", "structure", "struct", "the", "a", "an",
	"of", "in", "at", "and", "or", "is", "are", "that", "this", "it", "they", "there",
	"value", "values", "range", "ranges", "total", "width", "layout", "offset", "note",
	"notes",
};

/* What a serialized-layout table calls its columns. */

static const char *const label_heads[] = {
	"component", "field", "member", "name", "item", "subfield", "element", NULL,
};

static const char *const offset_heads[] = {
	"offset", "position", "start", "octet", "byte", NULL,
};

static const char *const length_heads[] = {
	"length", "size", "extent", "width", "octets", "bytes", NULL,
};

static const char *const upper_halves[] = { "upper", "high", "most significant" };

/**
 * @brief Tells whether a text contains one of a list of words.
 *
 * @param text   Text to search.
 * @param words  The words.
 * @param count  How many.
 * @return true when one is a substring of the text.
 */

static bool contains_any(const char *text, const char *const *words, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++) {
		if (sp_contains(text, words[i]))
			return true;
	}

	return false;
}

/**
 * @brief Converts a byte offset in a text to a code-point offset.
 *
 * @param text  The text.
 * @param at    Byte offset.
 * @return The number of code points before it.
 */

static int64_t cp_at(const char *text, ssize_t at)
{
	return (int64_t)sp_cplen(sp_strndup(text, (size_t)at));
}

/**
 * @brief Gives the span of a match, in code points.
 *
 * @param text   The subject.
 * @param match  The match.
 * @return [start, end].
 */

static sp_val *span_of(const char *text, const struct sp_match *match)
{
	return spv_list_of(2, spv_int(cp_at(text, sp_match_start(match, 0))),
			   spv_int(cp_at(text, sp_match_end(match, 0))));
}

/**
 * @brief Reads a run of decimal digits.
 *
 * @param digits  The digits.
 * @return Their value.
 */

static int64_t number(const char *digits)
{
	return strtoll(digits, NULL, 10);
}

/**
 * @brief Gives the answer with its markdown flattened, character positions intact.
 *
 * @param text  The answer; NULL reads as "".
 * @return The text with emphasis characters replaced by spaces.
 */

static char *readable(const char *text)
{
	return sp_re_sub_p(EMPHASIS, 0, " ", text ? text : "", 0);
}

/**
 * @brief Gives the form labels are compared in: case, spacing and punctuation off.
 *
 * @param label  The label; NULL reads as "".
 * @return Its lower-case letters and digits.
 */

static char *key_of(const char *label)
{
	return sp_re_sub_p("[^a-z0-9]+", 0, "", sp_lower(label ? label : ""), 0);
}

/**
 * @brief Gives the last few words of a captured span, where the actual name sits.
 *
 * @param label  The span.
 * @return Its words after the leading noise words, at most the last six.
 */

static char *tail(const char *label)
{
	struct sp_strv *parts = sp_re_split_p("[\\s,/]+", 0, sp_strip(label ? label : ""), 0);
	struct sp_strv *words = sp_strv_new();
	size_t i, first = 0;

	for (i = 0; i < parts->len; i++) {
		if (*parts->items[i])
			sp_strv_push(words, parts->items[i]);
	}

	while (first < words->len) {
		const char *lowered = sp_lower(words->items[first]);
		bool is_noise = false;

		for (i = 0; i < SP_ARRAY_LEN(noise) && !is_noise; i++)
			is_noise = sp_streq(lowered, noise[i]);

		if (!is_noise)
			break;

		first++;
	}

	words = sp_strv_slice(words, (int64_t)first, (int64_t)words->len);

	return sp_join(" ", sp_strv_slice(words, words->len > 6 ? (int64_t)words->len - 6 : 0,
					  (int64_t)words->len));
}

/**
 * @brief Creates an empty ledger.
 *
 * @return The ledger.
 */

struct evidence_ledger *evidence_ledger_new(void)
{
	struct evidence_ledger *self = SP_NEW(struct evidence_ledger);

	self->established = spv_dict();
	self->unresolved = spv_dict();
	self->word_widths = spv_dict();
	self->structures = spv_list();
	self->sources = spv_list();
	self->octet_fields = spv_dict();
	self->word_fields = spv_dict();
	self->cell_fields = spv_dict();
	self->members = spv_dict();
	self->record = spv_dict();
	self->fetch_facts = sp_vec_new();

	return self;
}

/**
 * @brief Refuses an entry that is not a dict, as reading a key of it would.
 *
 * @param item  The entry.
 * @return true when it is a dict; false with AttributeError pending otherwise.
 */

static bool is_entry(const sp_val *item)
{
	if (spv_is_dict(item))
		return true;

	sp_raise(&AttributeError, "object has no attribute 'get'");

	return false;
}

/**
 * @brief Records a label present in the evidence with no position.
 *
 * @param self   Ledger to extend.
 * @param label  The label.
 */

static void add_unresolved(struct evidence_ledger *self, sp_val *label)
{
	spv_set(self->unresolved, key_of(spv_to_str(label)), label);
}

/**
 * @brief Appends a value to a list unless the list already holds it.
 *
 * @param list   The list.
 * @param value  The value.
 */

static void append_new(sp_val *list, sp_val *value)
{
	if (!spv_contains(list, value))
		spv_append(list, value);
}

/**
 * @brief Reads one result of the structure tool. The payload is not modified.
 *
 * @param self     Ledger to extend.
 * @param payload  Parsed result; anything but a dict contributes nothing.
 * @return `self`; NULL with a pending error on failure.
 * @exception AttributeError, KeyError when an entry of the payload does not
 *            have the shape the structure tool gives.
 */

struct evidence_ledger *evidence_ledger_observe(struct evidence_ledger *self,
						const sp_val *payload)
{
	sp_val *definition, *fields, *item, *word;

	if (!spv_is_dict(payload))
		return self;

	definition = spv_get(payload, "definition_id");

	if (spv_truthy(definition))
		append_new(self->structures, definition);

	SPV_LIST_FOREACH(spv_get(payload, "citation_source_ids"), item)
		append_new(self->sources, item);

	if (sp_streq(spv_get_str(payload, "structural_completeness"), "STRUCTURALLY_INCOMPLETE"))
		self->incomplete = true;

	fields = spv_get(payload, "fields");

	if (!spv_truthy(fields))
		fields = spv_get(payload, "established_fields");

	SPV_LIST_FOREACH(fields, item) {
		sp_val *label;

		if (!is_entry(item))
			return NULL;

		label = spv_get(item, "display_label");

		if (!spv_truthy(label))
			label = spv_get(item, "normative_label");

		if (!spv_truthy(label))
			continue;

		if (!spv_get(item, "msb") ||
		    sp_streq(spv_get_str(item, "position_source"), "UNKNOWN")) {
			add_unresolved(self, label);
			continue;
		}

		if (!spv_has(item, "lsb")) {
			sp_raise(&KeyError, "'lsb'");

			return NULL;
		}

		spv_set(self->established, key_of(spv_to_str(label)),
			spv_dict_of("label", label, "msb", spv_get(item, "msb"), "lsb",
				    spv_get(item, "lsb"), "width", spv_get(item, "width"),
				    "word_index", spv_get(item, "word_index"), "source",
				    spv_get(item, "normative_source_id"), NULL));
	}

	SPV_LIST_FOREACH(spv_get(payload, "unresolved"), item) {
		if (!is_entry(item))
			return NULL;

		if (spv_truthy(spv_get(item, "label")))
			add_unresolved(self, spv_get(item, "label"));
	}

	SPV_LIST_FOREACH(spv_get(payload, "words"), word) {
		sp_val *index, *label;

		if (!is_entry(word))
			return NULL;

		index = spv_get(word, "word_index");

		if (index && spv_truthy(spv_get(word, "word_width")))
			spv_set(self->word_widths, spv_to_str(index), spv_get(word, "word_width"));

		SPV_LIST_FOREACH(spv_get(word, "unpositioned_labels"), label)
			add_unresolved(self, label);

		SPV_LIST_FOREACH(spv_get(word, "unresolved_labels"), item) {
			if (!is_entry(item))
				return NULL;

			if (spv_truthy(spv_get(item, "label")))
				add_unresolved(self, spv_get(item, "label"));
		}
	}

	return self;
}

static void record_fact(struct evidence_ledger *self, struct normative_fact *fact);

/**
 * @brief Reads one result of the fetch tool. The payload is not modified.
 *
 * Only what the requirement says is stored. A length without an offset stays
 * a length: deriving the offset from the record's spare octets is arithmetic
 * about a hole, not an assignment.
 *
 * @param self     Ledger to extend.
 * @param payload  Parsed result.
 * @return `self`; NULL with a pending error on failure.
 */

struct evidence_ledger *evidence_ledger_observe_fetch(struct evidence_ledger *self,
						      const sp_val *payload)
{
	struct sp_vec *facts = evidence_fetch_unit_facts(payload);
	size_t i;

	if (!facts)
		return NULL;

	for (i = 0; i < facts->len; i++)
		record_fact(self, static_cast<struct normative_fact*>(facts->items[i]));

	return self;
}

/**
 * @brief Records one fact a fetched requirement states.
 *
 * @param self  Ledger to extend.
 * @param fact  The fact; one without a label is ignored.
 */

static void record_fact(struct evidence_ledger *self, struct normative_fact *fact)
{
	const char *key = normative_fact_key(fact);
	const char *kind = fact->fact_class;

	if (sp_empty(key))
		return;

	sp_vec_push(self->fetch_facts, fact);

	if (!sp_empty(fact->source_id))
		append_new(self->sources, spv_str(fact->source_id));

	if (sp_streq(kind, EVIDENCE_FETCH_MEMBERSHIP)) {
		spv_setdefault(self->members, key, spv_str(fact->label));

		return;
	}

	if (sp_streq(kind, EVIDENCE_FETCH_RECORD_LENGTH) ||
	    sp_streq(kind, EVIDENCE_FETCH_RECORD_WORD_COUNT)) {
		spv_setdefault(self->record, "label", spv_str(fact->label));

		if (fact->octets)
			spv_set(self->record, "octets", fact->octets);

		if (fact->words)
			spv_set(self->record, "words", fact->words);

		if (fact->word_width)
			spv_set(self->record, "word_width", fact->word_width);

		return;
	}

	if (sp_streq(kind, EVIDENCE_FETCH_FIELD_WORD_INDEX)) {
		spv_set(self->word_fields, key,
			spv_dict_of("label", spv_str(fact->label), "word_index", fact->word_index,
				    "provenance", normative_fact_provenance(fact), NULL));

		return;
	}

	if (sp_streq(kind, EVIDENCE_FETCH_FIELD_RANGE)) {
		spv_setdefault(self->established, key,
			       spv_dict_of("label", spv_str(fact->label), "msb", fact->msb, "lsb",
					   fact->lsb, "width",
					   spv_int(spv_as_int(fact->msb, 0) -
						   spv_as_int(fact->lsb, 0) + 1),
					   "word_index", NULL, "source",
					   fact->source_id ? spv_str(fact->source_id) : NULL,
					   NULL));

		return;
	}

	if (sp_streq(kind, EVIDENCE_FETCH_FIELD_OFFSET) ||
	    sp_streq(kind, EVIDENCE_FETCH_FIELD_LENGTH)) {
		sp_val *slot = spv_setdefault(
			self->octet_fields, key,
			spv_dict_of("label", spv_str(fact->label), "offset", NULL, "length", NULL,
				    "provenance", normative_fact_provenance(fact), NULL));

		spv_setdefault(self->members, key, spv_str(fact->label));

		if (fact->offset) {
			spv_set(slot, "offset", fact->offset);
			spv_set(slot, "provenance", normative_fact_provenance(fact));
		}

		if (fact->length)
			spv_set(slot, "length", fact->length);
	}
}

/**
 * @brief Reads the diagram cells behind one fetched unit. Nothing is derived.
 *
 * @param self   Ledger to extend.
 * @param cells  The cells, struct cell * of standard/diagram_geometry; NULL
 *               for none.
 * @return `self`.
 */

struct evidence_ledger *evidence_ledger_observe_cells(struct evidence_ledger *self,
						      const struct sp_vec *cells)
{
	size_t i;

	for (i = 0; cells && i < cells->len; i++) {
		const struct cell *cell = static_cast<const struct cell*>(cells->items[i]);
		const char *key = cell_key(cell);

		if (sp_empty(key))
			continue;

		spv_setdefault(self->cell_fields, key,
			       spv_dict_of("label", spv_str(cell->label), "msb", spv_int(cell->msb),
					   "lsb", spv_int(cell->lsb), "column", cell_column(cell),
					   "provenance", cell_provenance(cell), NULL));

		if (!sp_empty(cell->source_id))
			append_new(self->sources, spv_str(cell->source_id));
	}

	return self;
}

/**
 * @brief Collects the octets the evidence places, as numbers.
 *
 * @param self     Ledger to ask.
 * @param covered  Set to extend, of decimal text.
 */

static void add_positioned(const struct evidence_ledger *self, struct sp_set *covered)
{
	const char *key;
	sp_val *item;

	SPV_DICT_FOREACH(self->octet_fields, key, item) {
		sp_val *offset = spv_get(item, "offset");
		int64_t at, end;

		(void)key;

		if (!offset || !spv_truthy(spv_get(item, "length")))
			continue;

		at = spv_as_int(offset, 0);
		end = at + spv_as_int(spv_get(item, "length"), 0);

		for (; at < end; at++)
			sp_set_add(covered, sp_fmt("%lld", (long long)at));
	}
}

/**
 * @brief Collects the octets the evidence actually places.
 *
 * @param self  Ledger to ask.
 * @return The octet indexes of every field with an offset and a length, each
 *         as decimal text.
 */

struct sp_set *evidence_ledger_positioned_octets(const struct evidence_ledger *self)
{
	struct sp_set *covered = sp_set_new();

	add_positioned(self, covered);

	return covered;
}

/**
 * @brief Tells whether the ledger holds any structural fact.
 *
 * @param self  Ledger to ask.
 * @return true when a field, a label, a record or a cell was observed.
 */

bool evidence_ledger_knows_anything(const struct evidence_ledger *self)
{
	return spv_len(self->established) || spv_len(self->unresolved) ||
	       spv_len(self->octet_fields) || spv_len(self->word_fields) ||
	       spv_len(self->record) || spv_len(self->cell_fields);
}

/**
 * @brief Tells whether a range is described as a hole rather than assigned to a name.
 *
 * @param text  The answer.
 * @param span  The claim's [start, end], in code points.
 * @return true when a word describing a hole lies within 120 characters of it.
 */

static bool arithmetic_context(const char *text, const sp_val *span)
{
	int64_t start = spv_as_int(spv_at(span, 0), 0);
	int64_t end = spv_as_int(spv_at(span, 1), 0);
	char *window = sp_lower(sp_cpslice(text, start > 120 ? start - 120 : 0, end + 120));

	return contains_any(window, arithmetic, SP_ARRAY_LEN(arithmetic));
}

/**
 * @brief Collects every concrete (label, range-or-width) assertion the answer makes.
 *
 * @param text  The flattened answer.
 * @return A list of claim dicts.
 */

static sp_val *claims(const char *text)
{
	sp_val *found = spv_list();
	struct sp_vec *matches;
	size_t i;
	int order;

	matches = sp_re_finditer_p(C_MEMBER, 0, text);

	for (i = 0; matches && i < matches->len; i++) {
		struct sp_match *m = static_cast<struct sp_match*>(matches->items[i]);

		spv_append(found, spv_dict_of("label", spv_str(sp_match_group(m, 1)), "kind",
					      spv_str("STRUCTURE_MEMBER"), "detail",
					      spv_str(sp_fmt("%s : %s", sp_match_group(m, 1),
							     sp_match_group(m, 2))),
					      "span", span_of(text, m), NULL));
	}

	for (order = 0; order < 2; order++) {
		matches = sp_re_finditer_p(order ? RANGE_THEN_LABEL : LABEL_THEN_RANGE, SP_RE_I,
					   text);

		for (i = 0; matches && i < matches->len; i++) {
			struct sp_match *m = static_cast<struct sp_match*>(matches->items[i]);
			const char *label, *high, *low;

			if (!order) {
				label = sp_match_group(m, 1);
				high = sp_match_group(m, 2);
				low = sp_match_group(m, 3);
			} else {
				high = sp_match_group(m, 1);
				low = sp_match_group(m, 2);
				label = sp_match_group(m, 3);
			}

			spv_append(found, spv_dict_of("label", spv_str(tail(label)), "kind",
						      spv_str("FIELD_RANGE"), "detail",
						      spv_str(sp_fmt("bits %s..%s", high, low)), "msb",
						      spv_int(number(high)), "lsb",
						      spv_int(number(low)), "span", span_of(text, m),
						      NULL));
		}
	}

	matches = sp_re_finditer_p(TABLE_ROW, SP_RE_M, text);

	for (i = 0; matches && i < matches->len; i++) {
		struct sp_match *m = static_cast<struct sp_match*>(matches->items[i]);

		spv_append(found, spv_dict_of("label", spv_str(tail(sp_match_group(m, 1))), "kind",
					      spv_str("FIELD_RANGE"), "detail",
					      spv_str(sp_fmt("bits %s..%s", sp_match_group(m, 2),
							     sp_match_group(m, 3))),
					      "msb", spv_int(number(sp_match_group(m, 2))), "lsb",
					      spv_int(number(sp_match_group(m, 3))), "span",
					      span_of(text, m), NULL));
	}

	matches = sp_re_finditer_p(WIDTH, SP_RE_I, text);

	for (i = 0; matches && i < matches->len; i++) {
		struct sp_match *m = static_cast<struct sp_match*>(matches->items[i]);

		spv_append(found, spv_dict_of("label", spv_str(tail(sp_match_group(m, 1))), "kind",
					      spv_str("FIELD_WIDTH"), "detail",
					      spv_str(sp_fmt("%s bits", sp_match_group(m, 2))),
					      "width", spv_int(number(sp_match_group(m, 2))),
					      "span", span_of(text, m), NULL));
	}

	return found;
}

static sp_val *one_table(const struct sp_strv *rows, const char *whole);

/**
 * @brief Reads the rows of every serialized-layout table, by what its header says.
 *
 * @param text  The flattened answer.
 * @return A list of octet claim dicts.
 */

static sp_val *table_octet_claims(const char *text)
{
	sp_val *found = spv_list();
	struct sp_strv *lines = sp_splitlines(text, false);
	struct sp_strv *rows = sp_strv_new();
	size_t i;

	for (i = 0; i < lines->len; i++) {
		if (sp_startswith(sp_strip(lines->items[i]), "|")) {
			sp_strv_push(rows, lines->items[i]);
			continue;
		}

		spv_extend(found, one_table(rows, text));
		rows = sp_strv_new();
	}

	spv_extend(found, one_table(rows, text));

	return found;
}

/**
 * @brief Splits a table line into its stripped cells.
 *
 * @param line  The line.
 * @return The cells between the outer bars.
 */

static struct sp_strv *cells_of(const char *line)
{
	struct sp_strv *parts = sp_split(sp_strip_chars(sp_strip(line), "|"), "|");
	struct sp_strv *cells = sp_strv_new();
	size_t i;

	for (i = 0; i < parts->len; i++)
		sp_strv_push(cells, sp_strip(parts->items[i]));

	return cells;
}

/**
 * @brief Finds the first header cell containing one of the wanted words.
 *
 * @param header  The lower-cased header cells.
 * @param wanted  The words, NULL-terminated.
 * @return Its index, or -1.
 */

static ssize_t column_of(const struct sp_strv *header, const char *const *wanted)
{
	size_t i, j;

	for (i = 0; i < header->len; i++) {
		for (j = 0; wanted[j]; j++) {
			if (sp_contains(header->items[i], wanted[j]))
				return (ssize_t)i;
		}
	}

	return -1;
}

/**
 * @brief Reads one markdown table's placements, by what its header says.
 *
 * The columns are identified from their headings rather than by position.
 * Without a heading for both the label and the offset there is nothing to
 * read: guessing which column is which would put a wrong label on a right
 * number.
 *
 * @param rows   The table's lines, header first.
 * @param whole  The answer, to locate each row in.
 * @return A list of octet claim dicts.
 */

static sp_val *one_table(const struct sp_strv *rows, const char *whole)
{
	sp_val *found = spv_list();
	struct sp_strv *header = sp_strv_new(), *head;
	ssize_t offset_at, label_at, length_at;
	size_t i;

	if (rows->len < 2)
		return found;

	head = cells_of(rows->items[0]);

	for (i = 0; i < head->len; i++)
		sp_strv_push(header, sp_lower(head->items[i]));

	offset_at = column_of(header, offset_heads);
	label_at = column_of(header, label_heads);
	length_at = column_of(header, length_heads);

	if (offset_at < 0 || label_at < 0 || label_at == offset_at)
		return found;

	for (i = 1; i < rows->len; i++) {
		const char *line = rows->items[i];
		struct sp_strv *cells = cells_of(line);
		const char *label, *digits;
		sp_val *length = NULL;
		ssize_t at;

		if ((size_t)(offset_at > label_at ? offset_at : label_at) >= cells->len)
			continue;

		label = cells->items[label_at];

		if (!*label || !*sp_strip_chars(label, "-: "))
			continue;

		digits = sp_match_group(sp_re_match_p("^(\\d{1,4})\\b", 0, cells->items[offset_at]),
					1);

		if (!digits)
			continue;

		if (length_at >= 0 && (size_t)length_at < cells->len) {
			const char *size = sp_match_group(
				sp_re_match_p("^(\\d{1,4})\\b", 0, cells->items[length_at]), 1);

			length = size ? spv_int(number(size)) : NULL;
		}

		at = sp_find(whole, line);

		spv_append(found,
			   spv_dict_of("label", spv_str(tail(label)), "kind", spv_str("OCTET_OFFSET"),
				       "detail", spv_str(sp_fmt("octet offset %s", digits)), "offset",
				       spv_int(number(digits)), "length", length, "span",
				       at >= 0 ? spv_list_of(2, spv_int(cp_at(whole, at)),
							     spv_int(cp_at(whole, at) +
								     (int64_t)sp_cplen(line))) :
						 spv_list_of(2, spv_int(0), spv_int(0)),
				       NULL));
	}

	return found;
}

/**
 * @brief Gives the name the sentence gave, when the number sits away from it.
 *
 * @param text  The answer.
 * @param at    Byte offset of the number's match.
 * @return The last words of the line before it, letters only.
 */

static char *label_before(const char *text, ssize_t at)
{
	int64_t end = cp_at(text, at);
	char *head = sp_cpslice(text, end > 110 ? end - 110 : 0, end);

	head = (char *)sp_strv_at(sp_split(head, "\n"), -1);

	return tail(sp_re_sub_p("[^A-Za-z ]+", 0, " ", head, 0));
}

/**
 * @brief Adds an octet claim unless it overlaps one already taken.
 *
 * @param found   Claims so far.
 * @param label   Its label.
 * @param low     Its offset.
 * @param length  Its length, an int; NULL when not stated.
 * @param span    Its [start, end].
 */

static void add_octet(sp_val *found, const char *label, int64_t low, sp_val *length, sp_val *span)
{
	int64_t start = spv_as_int(spv_at(span, 0), 0);
	int64_t end = spv_as_int(spv_at(span, 1), 0);
	sp_val *claim;

	SPV_LIST_FOREACH(found, claim) {
		const sp_val *taken = spv_get(claim, "span");

		if (start < spv_as_int(spv_at(taken, 1), 0) && spv_as_int(spv_at(taken, 0), 0) < end)
			return;
	}

	spv_append(found, spv_dict_of("label", spv_str(label), "kind", spv_str("OCTET_OFFSET"),
				      "detail", spv_str(sp_fmt("octet offset %lld", (long long)low)),
				      "offset", spv_int(low), "length", length, "span", span, NULL));
}

/**
 * @brief Collects every concrete octet placement the answer makes.
 *
 * @param text  The flattened answer.
 * @return A list of octet claim dicts.
 */

static sp_val *octet_claims(const char *text)
{
	sp_val *found = table_octet_claims(text);
	struct sp_vec *matches;
	size_t i;

	matches = sp_re_finditer_p(OCTET_OFFSET_LENGTH, SP_RE_I, text);

	for (i = 0; matches && i < matches->len; i++) {
		struct sp_match *m = static_cast<struct sp_match*>(matches->items[i]);

		add_octet(found, label_before(text, sp_match_start(m, 0)),
			  number(sp_match_group(m, 1)), spv_int(number(sp_match_group(m, 2))),
			  span_of(text, m));
	}

	matches = sp_re_finditer_p(OCTET_SENTENCE, SP_RE_I, text);

	for (i = 0; matches && i < matches->len; i++) {
		struct sp_match *m = static_cast<struct sp_match*>(matches->items[i]);
		const char *high = sp_match_group(m, 3);
		int64_t low = number(sp_match_group(m, 2));

		add_octet(found, tail(sp_match_group(m, 1)), low,
			  high ? spv_int(number(high) - low + 1) : NULL, span_of(text, m));
	}

	matches = sp_re_finditer_p(OCTET_FROM_TO, SP_RE_I, text);

	for (i = 0; matches && i < matches->len; i++) {
		struct sp_match *m = static_cast<struct sp_match*>(matches->items[i]);
		int64_t low = number(sp_match_group(m, 1));
		int64_t high = number(sp_match_group(m, 2));

		add_octet(found, label_before(text, sp_match_start(m, 0)), low,
			  spv_int(high - low + 1), span_of(text, m));
	}

	return found;
}

/**
 * @brief Splits a text into its non-blank sentences.
 *
 * @param text  Text to split; NULL reads as "".
 * @return The parts between sentence ends and line breaks, blank ones dropped.
 */

static struct sp_strv *sentences(const char *text)
{
	struct sp_strv *parts = sp_re_split_p("(?<=[.!?])\\s+|\\n+", 0, text ? text : "", 0);
	struct sp_strv *kept = sp_strv_new();
	size_t i;

	for (i = 0; i < parts->len; i++) {
		if (!sp_empty(sp_strip(parts->items[i])))
			sp_strv_push(kept, parts->items[i]);
	}

	return kept;
}

/**
 * @brief Collects every fact a denial could contradict, with the dimension it is about.
 *
 * @param ledger  What the evidence established.
 * @return A dict: key -> [label, dimension, where].
 */

static sp_val *placed_facts(const struct evidence_ledger *ledger)
{
	sp_val *found = spv_dict();
	const char *key;
	sp_val *item;

	SPV_DICT_FOREACH(ledger->word_fields, key, item)
		spv_set(found, key,
			spv_list_of(3, spv_get(item, "label"), spv_str(NORMATIVE_DIMENSIONS_WORD),
				    spv_str(sp_fmt("word %s",
						   spv_to_str(spv_get(item, "word_index"))))));

	SPV_DICT_FOREACH(ledger->octet_fields, key, item) {
		if (spv_get(item, "offset"))
			spv_set(found, key,
				spv_list_of(3, spv_get(item, "label"),
					    spv_str(NORMATIVE_DIMENSIONS_OFFSET),
					    spv_str(sp_fmt("octet offset %s",
							   spv_to_str(spv_get(item, "offset"))))));
	}

	SPV_DICT_FOREACH(ledger->established, key, item) {
		if (spv_get(item, "msb"))
			spv_setdefault(found, key,
				       spv_list_of(3, spv_get(item, "label"),
						   spv_str(NORMATIVE_DIMENSIONS_BITS),
						   spv_str(sp_fmt("bits %s..%s",
								  spv_to_str(spv_get(item, "msb")),
								  spv_to_str(spv_get(item, "lsb"))))));
	}

	return found;
}

/**
 * @brief Finds the sentences that deny a fact the evidence states outright.
 *
 * A denial is about one dimension, and it can only contradict a fact in that
 * same dimension. An omission is not a denial: the sentence has to name the
 * field. A denial whose dimension cannot be resolved contradicts nothing.
 *
 * @param text    The flattened answer.
 * @param ledger  What the evidence established.
 * @return A list of violation dicts.
 */

static sp_val *denials(const char *text, const struct evidence_ledger *ledger)
{
	sp_val *violations = spv_list();
	sp_val *placed = placed_facts(ledger);
	struct sp_strv *parts;
	size_t i, j;

	if (!spv_len(placed))
		return violations;

	parts = sentences(text);

	for (i = 0; i < parts->len; i++) {
		const char *sentence = parts->items[i];
		char *lowered = sp_lower(sentence);
		struct sp_vec *matches = sp_re_finditer_p(DENIAL_ONLY, SP_RE_I, lowered);

		for (j = 0; matches && j < matches->len; j++) {
			const char *denied = normative_dimensions_dimension_of(
				lowered, sp_match_end(static_cast<const struct sp_match*>(matches->items[j]), 0));
			const char *key;
			sp_val *fact;

			if (!denied)
				continue;

			SPV_DICT_FOREACH(placed, key, fact) {
				const char *label = spv_to_str(spv_at(fact, 0));
				ssize_t at;

				(void)key;

				if (!sp_streq(spv_as_str(spv_at(fact, 1)), denied) ||
				    !sp_contains(lowered, sp_lower(label)))
					continue;

				at = sp_find(text, sentence);
				spv_append(
					violations,
					spv_dict_of(
						"label", spv_at(fact, 0), "kind",
						spv_str(EVIDENCE_GUARD_CONTRADICTS_ESTABLISHED_EVIDENCE),
						"detail", spv_str(sp_cpslice(sp_strip(sentence), 0, 160)),
						"span",
						at >= 0 ? spv_list_of(2, spv_int(cp_at(text, at)),
								      spv_int(cp_at(text, at) +
									      (int64_t)sp_cplen(
										      sentence))) :
							  spv_list_of(2, spv_int(0), spv_int(0)),
						"reason",
						spv_str(sp_fmt("the evidence establishes %s at %s", label,
							       spv_to_str(spv_at(fact, 2)))),
						NULL));
			}
		}
	}

	return violations;
}

/**
 * @brief Copies a claim and adds the reason it is refused.
 *
 * @param claim   The claim.
 * @param reason  Why it is refused.
 * @return The violation.
 */

static sp_val *refused(const sp_val *claim, const char *reason)
{
	sp_val *violation = spv_copy(claim);

	spv_set_str(violation, "reason", reason);

	return violation;
}

static sp_val *octet_violations(const char *text, const struct evidence_ledger *ledger);

static sp_val *cell_violations(const char *text, const struct evidence_ledger *ledger);

/**
 * @brief Finds the unsupported concrete structural claims in a finished answer.
 *
 * A label bound to a bit range, a width or an octet position is checked
 * against the ledger; a range described as a hole ("bits 31..16 remain
 * unclaimed") is an arithmetic observation and is left alone. A ledger that
 * knows nothing judges nothing.
 *
 * @param answer  Answer to read, markdown included; NULL reads as "".
 * @param ledger  What the evidence established.
 * @return A list of dicts, each a claim ("label", "kind", "detail", "span" as
 *         [start, end] in code points, and what its kind carries) with the
 *         "reason" it is refused. NULL with a pending error on failure.
 */

sp_val *evidence_guard_validate(const char *answer, const struct evidence_ledger *ledger)
{
	char *text = readable(answer);
	sp_val *violations = spv_list();
	sp_val *claim, *found;

	if (!evidence_ledger_knows_anything(ledger))
		return violations;

	SPV_LIST_FOREACH(claims(text), claim) {
		char *key = key_of(spv_get_str(claim, "label"));
		const char *kind = spv_get_str(claim, "kind");
		sp_val *known;

		if (!*key)
			continue;

		/* "bits 31..16 remain unclaimed" states a gap, not an assignment. */

		if (!sp_streq(kind, "STRUCTURE_MEMBER") &&
		    arithmetic_context(text, spv_get(claim, "span")))
			continue;

		known = spv_get(ledger->established, key);

		if (spv_truthy(known)) {
			if (sp_streq(kind, "FIELD_RANGE") &&
			    (!spv_eq(spv_get(claim, "msb"), spv_get(known, "msb")) ||
			     !spv_eq(spv_get(claim, "lsb"), spv_get(known, "lsb"))))
				spv_append(violations,
					   refused(claim, "range contradicts the established "
							  "position"));

			continue;
		}

		if (spv_has(ledger->unresolved, key)) {
			spv_append(violations,
				   refused(claim, "the label is present in the evidence with no "
						  "established position or width"));
			continue;
		}

		if (contains_any(key, invented, SP_ARRAY_LEN(invented)))
			spv_append(violations,
				   refused(claim, "a structural region the evidence does not name"));
	}

	found = octet_violations(text, ledger);

	if (!found)
		return NULL;

	spv_extend(violations, found);
	spv_extend(violations, cell_violations(text, ledger));
	spv_extend(violations, denials(text, ledger));

	return violations;
}

static const char *resolve(const char *key, const sp_val *known);

/**
 * @brief Tells whether the structure places a field in exactly the half being claimed.
 *
 * A field positioned at bits 31..16 of a 32-bit word is in the upper half,
 * and saying so is a restatement rather than an inference.
 *
 * @param label   The field, as the answer named it.
 * @param half    The half claimed ("upper", "low", "most significant"...).
 * @param ledger  What the evidence established.
 * @return true when the established position is that half.
 */

static bool names_the_established_half(const char *label, const char *half,
				       const struct evidence_ledger *ledger)
{
	const char *found = resolve(key_of(label), ledger->established);
	sp_val *placed = spv_get(ledger->established, found ? found : "");
	sp_val *width_val;
	int64_t width;
	bool upper, lower;
	const char *lowered = sp_lower(half);
	size_t i;

	if (!spv_truthy(placed) || !spv_get(placed, "msb"))
		return false;

	width_val = spv_get(ledger->word_widths, spv_to_str(spv_get(placed, "word_index")));
	width = spv_truthy(width_val) ? spv_as_int(width_val, 32) : 32;
	upper = spv_eq(spv_get(placed, "msb"), spv_int(width - 1)) &&
		spv_eq(spv_get(placed, "lsb"), spv_int(width / 2));
	lower = spv_eq(spv_get(placed, "msb"), spv_int(width / 2 - 1)) &&
		spv_eq(spv_get(placed, "lsb"), spv_int(0));

	for (i = 0; i < SP_ARRAY_LEN(upper_halves); i++) {
		if (sp_streq(lowered, upper_halves[i]))
			return upper;
	}

	return lower;
}

/**
 * @brief Adds a cell-local refusal, once per field and claim.
 *
 * @param violations  Violations so far.
 * @param seen        (label, detail) pairs already refused.
 * @param claim       The claim.
 * @param known       The cell's ledger entry.
 * @param detail      What the claim said.
 */

static void refuse_cell(sp_val *violations, struct sp_set *seen, const sp_val *claim,
			const sp_val *known, const char *detail)
{
	const char *label = spv_to_str(spv_get(known, "label"));
	char *key = sp_cat(label, "\x1f", detail, NULL);
	sp_val *violation;

	if (sp_set_has(seen, key))
		return;

	sp_set_add(seen, key);
	violation = spv_copy(claim);
	spv_set_str(violation, "kind", EVIDENCE_GUARD_CELL_LOCAL_RANGE_USED_AS_GLOBAL);
	spv_set_str(violation, "detail", detail);
	spv_set_str(violation, "reason",
		    sp_fmt("the diagram prints %s with the range %s..%s inside its own cell; no "
			   "evidence places that cell in the enclosing word",
			   label, spv_to_str(spv_get(known, "msb")),
			   spv_to_str(spv_get(known, "lsb"))));
	spv_append(violations, violation);
}

/**
 * @brief Finds cell-local diagram ranges used as positions in the enclosing word.
 *
 * Two cells that both print (15..0) are two sixteen-bit quantities, not one
 * word split between them. Restating a cell's own range is fine, and so is
 * the position the approved structure establishes; moving it is not.
 *
 * @param text    The flattened answer.
 * @param ledger  What the evidence established.
 * @return A list of violation dicts.
 */

static sp_val *cell_violations(const char *text, const struct evidence_ledger *ledger)
{
	sp_val *violations = spv_list();
	struct sp_set *seen = sp_set_new();
	struct sp_vec *matches;
	sp_val *claim;
	size_t i;

	if (!spv_len(ledger->cell_fields))
		return violations;

	SPV_LIST_FOREACH(claims(text), claim) {
		const char *key, *found;
		sp_val *known, *placed;

		if (!sp_streq(spv_get_str(claim, "kind"), "FIELD_RANGE"))
			continue;

		key = resolve(key_of(spv_get_str(claim, "label")), ledger->cell_fields);
		known = key ? spv_get(ledger->cell_fields, key) : NULL;

		if (!known)
			continue;

		/*
		 * A field the approved structure positions is positioned; only
		 * the position it establishes is allowed through.
		 */

		found = resolve(key_of(spv_get_str(claim, "label")), ledger->established);
		placed = spv_get(ledger->established, found ? found : "");

		if (spv_truthy(placed) && spv_eq(spv_get(claim, "msb"), spv_get(placed, "msb")) &&
		    spv_eq(spv_get(claim, "lsb"), spv_get(placed, "lsb")))
			continue;

		/* The answer is repeating what the cell prints, which is supported. */

		if (spv_eq(spv_get(claim, "msb"), spv_get(known, "msb")) &&
		    spv_eq(spv_get(claim, "lsb"), spv_get(known, "lsb")))
			continue;

		refuse_cell(violations, seen, claim, known, spv_get_str(claim, "detail"));
	}

	matches = sp_re_finditer_p(HALF_CLAIM, SP_RE_I, text);

	for (i = 0; matches && i < matches->len; i++) {
		struct sp_match *m = static_cast<struct sp_match*>(matches->items[i]);
		char *label = tail(sp_match_group(m, 1));
		const char *key = resolve(key_of(label), ledger->cell_fields);
		sp_val *known = key ? spv_get(ledger->cell_fields, key) : NULL;

		if (!known)
			continue;

		/* The same precedence, in the wording that carries no numbers. */

		if (names_the_established_half(label, sp_match_group(m, 2), ledger))
			continue;

		refuse_cell(violations, seen,
			    spv_dict_of("label", spv_str(label), "span", span_of(text, m), NULL),
			    known,
			    sp_fmt("the %s half of the word", sp_lower(sp_match_group(m, 2))));
	}

	return violations;
}

/**
 * @brief Finds the ledger entry an answer's wording refers to, when exactly one does.
 *
 * One label containing the other is the same field; two candidates mean the
 * wording is ambiguous, and an ambiguous label is not matched.
 *
 * @param key    The answer's label, as a key.
 * @param known  A dict keyed the same way.
 * @return The entry's key, or NULL.
 */

static const char *resolve(const char *key, const sp_val *known)
{
	const char *name, *hit = NULL;
	sp_val *value;
	size_t hits = 0;

	if (spv_has(known, key))
		return key;

	SPV_DICT_FOREACH(known, name, value) {
		(void)value;

		if (*name && (sp_contains(key, name) || sp_contains(name, key))) {
			hit = name;
			hits++;
		}
	}

	return hits == 1 ? hit : NULL;
}

/**
 * @brief Lists the record's members as the entailment check takes them.
 *
 * @param ledger  What the evidence established.
 * @return Vector of struct member *.
 */

static struct sp_vec *members_of(const struct evidence_ledger *ledger)
{
	struct sp_vec *found = sp_vec_new();
	const char *key;
	sp_val *item;

	SPV_DICT_FOREACH(ledger->octet_fields, key, item) {
		(void)key;
		sp_vec_push(found, member_new(spv_to_str(spv_get(item, "label")),
					      spv_get(item, "offset"), spv_get(item, "length")));
	}

	return found;
}

/**
 * @brief Copies a claim and adds the path that decided it.
 *
 * @param claim   The claim.
 * @param path    STRUCTURAL_ENTAILMENT_EXPLICIT, _DETERMINISTIC_ENTAILMENT or _REJECTED.
 * @param key     The ledger key it was read against.
 * @param reason  Why it was refused, or "".
 * @return The decided claim.
 */

static sp_val *decided_claim(const sp_val *claim, const char *path, const char *key,
			     const char *reason)
{
	sp_val *decided = spv_copy(claim);

	spv_set_str(decided, "path", path);
	spv_set_str(decided, "key", key);
	spv_set_str(decided, "reason", reason);

	return decided;
}

/**
 * @brief Decides every octet placement in the answer, with the path that decided it.
 *
 * Three outcomes, in order: the evidence states the position; it does not,
 * but the established constraints leave exactly one interval the claim could
 * occupy; or neither, in which case the claim is unsupported.
 *
 * @param text    The flattened answer.
 * @param ledger  What the evidence established.
 * @return A list of decided claim dicts; NULL with a pending error on failure.
 */

static sp_val *octet_paths(const char *text, const struct evidence_ledger *ledger)
{
	sp_val *decided = spv_list();
	sp_val *total, *claim;

	if (!(spv_len(ledger->octet_fields) || spv_len(ledger->record)))
		return decided;

	total = spv_get(ledger->record, "octets");

	SPV_LIST_FOREACH(octet_claims(text), claim) {
		const char *label = spv_get_str(claim, "label");
		const char *key = resolve(key_of(label), ledger->octet_fields);
		int64_t offset = spv_as_int(spv_get(claim, "offset"), 0);
		sp_val *length = spv_get(claim, "length");
		sp_val *known;
		struct proof *proof;
		bool named, outside;
		const char *reason;

		if (!key)
			key = key_of(label);

		known = spv_get(ledger->octet_fields, key);
		named = spv_has(ledger->members, key) || known ||
			contains_any(key, invented, SP_ARRAY_LEN(invented));

		if (!*key)
			continue;

		/*
		 * Once a normative label is bound to a range, the wording
		 * around it stops mattering: "Reserved fills the remaining
		 * octets 4..7" places Reserved.
		 */

		outside = total && (offset >= spv_as_int(total, 0) ||
				    offset + (spv_truthy(length) ? spv_as_int(length, 0) : 1) >
					    spv_as_int(total, 0));

		if (!named) {
			/*
			 * Octets the record does not have are refused whatever
			 * they are called, before the arithmetic reading is
			 * even considered.
			 */

			if (outside) {
				spv_append(decided,
					   decided_claim(claim, STRUCTURAL_ENTAILMENT_REJECTED, key,
							 sp_fmt("the claimed octets lie outside the "
								"established %s-octet record",
								spv_to_str(total))));
				continue;
			}

			if (arithmetic_context(text, spv_get(claim, "span")))
				continue;

			spv_append(decided, decided_claim(claim, STRUCTURAL_ENTAILMENT_REJECTED, key,
							  "a structural region the evidence does "
							  "not name"));
			continue;
		}

		if (known && spv_get(known, "offset")) {
			if (spv_eq(spv_get(claim, "offset"), spv_get(known, "offset")))
				spv_append(decided, decided_claim(claim,
								  STRUCTURAL_ENTAILMENT_EXPLICIT,
								  key, ""));
			else
				spv_append(decided,
					   decided_claim(claim, STRUCTURAL_ENTAILMENT_REJECTED, key,
							 "offset contradicts the established "
							 "position"));
			continue;
		}

		proof = structural_entailment_unique_placement(
			member_new(known ? spv_to_str(spv_get(known, "label")) : label, NULL,
				   known ? spv_get(known, "length") : NULL),
			members_of(ledger), total);

		if (!proof)
			return NULL;

		if (proof->entailed && spv_eq(spv_get(claim, "offset"), proof->low) &&
		    (!length || spv_eq(length, proof->width))) {
			sp_val *entry = decided_claim(claim,
						      STRUCTURAL_ENTAILMENT_DETERMINISTIC_ENTAILMENT,
						      key, "");

			spv_set(entry, "proof",
				spv_dict_of("interval", spv_list_of(2, proof->low, proof->high),
					    "extent", proof->extent, "occupied",
					    spv_deepcopy(proof->occupied), "width", proof->width,
					    NULL));
			spv_append(decided, entry);
			continue;
		}

		if (outside)
			reason = sp_fmt("the claimed octets lie outside the established %s-octet "
					"record",
					spv_to_str(total));
		else if (proof->entailed)
			reason = sp_fmt("the only placement the evidence forces is octets %s..%s",
					spv_to_str(proof->low), spv_to_str(proof->high));
		else
			reason = sp_fmt("the label is present in the evidence with no established "
					"octet offset, and none is forced (%s)",
					proof->reason);

		spv_append(decided, decided_claim(claim, STRUCTURAL_ENTAILMENT_REJECTED, key, reason));
	}

	return decided;
}

/**
 * @brief Lists the octet placements the fetched evidence does not support.
 *
 * @param text    The flattened answer.
 * @param ledger  What the evidence established.
 * @return The rejected claims without their path; NULL with a pending error.
 */

static sp_val *octet_violations(const char *text, const struct evidence_ledger *ledger)
{
	sp_val *paths = octet_paths(text, ledger);
	sp_val *found = spv_list();
	sp_val *claim;

	if (!paths)
		return NULL;

	SPV_LIST_FOREACH(paths, claim) {
		sp_val *violation;

		if (!sp_streq(spv_get_str(claim, "path"), STRUCTURAL_ENTAILMENT_REJECTED))
			continue;

		violation = spv_copy(claim);
		spv_del(violation, "path");
		spv_append(found, violation);
	}

	return found;
}

/**
 * @brief Lists the members with no stated offset whose position the constraints force.
 *
 * @param ledger  What the evidence established.
 * @return A dict: key -> [low, high], the only octet interval the member's
 *         stated length can occupy. NULL with a pending error on failure.
 */

sp_val *evidence_guard_entailed_octets(const struct evidence_ledger *ledger)
{
	sp_val *total = spv_get(ledger->record, "octets");
	sp_val *found = spv_dict();
	const char *key;
	sp_val *item;

	SPV_DICT_FOREACH(ledger->octet_fields, key, item) {
		struct proof *proof;

		if (spv_get(item, "offset"))
			continue;

		proof = structural_entailment_unique_placement(
			member_new(spv_to_str(spv_get(item, "label")), NULL, spv_get(item, "length")),
			members_of(ledger), total);

		if (!proof)
			return NULL;

		if (proof->entailed)
			spv_set(found, key, spv_list_of(2, proof->low, proof->high));
	}

	return found;
}

/**
 * @brief Orders octet fields: positioned first by offset, then by label.
 *
 * @param a    One [key, item] pair, an sp_val *.
 * @param b    The other.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int octet_order(const void *a, const void *b, void *ctx)
{
	const sp_val *x = spv_at(static_cast<const sp_val*>(a), 1), *y = spv_at(static_cast<const sp_val*>(b), 1);
	sp_val *xo = spv_get(x, "offset"), *yo = spv_get(y, "offset");
	int c;

	if (!xo != !yo)
		return !xo ? 1 : -1;

	c = spv_cmp(spv_truthy(xo) ? xo : spv_int(0), spv_truthy(yo) ? yo : spv_int(0));

	return c ? c : spv_cmp(spv_get(x, "label"), spv_get(y, "label"));
}

/**
 * @brief Orders entries by one field, then by label.
 *
 * @param a    One entry dict.
 * @param b    The other.
 * @param ctx  Name of the field, a const char *.
 * @return Negative, zero or positive.
 */

static int field_then_label(const void *a, const void *b, void *ctx)
{
	int c = spv_cmp(spv_get(static_cast<const sp_val*>(a), static_cast<const char*>(ctx)), spv_get(static_cast<const sp_val*>(b), static_cast<const char*>(ctx)));

	return c ? c : spv_cmp(spv_get(static_cast<const sp_val*>(a), "label"), spv_get(static_cast<const sp_val*>(b), "label"));
}

/**
 * @brief Lists the values of a dict sorted by one field, then by label.
 *
 * @param dict   The dict of entries.
 * @param field  The field to sort by.
 * @return The entries.
 */

static sp_val *sorted_values(const sp_val *dict, const char *field)
{
	sp_val *values = spv_list();
	const char *key;
	sp_val *item;

	SPV_DICT_FOREACH(dict, key, item) {
		(void)key;
		spv_append(values, item);
	}

	spv_sort(values, field_then_label, (void *)field);

	return values;
}

/**
 * @brief Writes the fetched facts, each as narrowly as the evidence states it.
 *
 * @param ledger  What the evidence established.
 * @return The lines; NULL with a pending error on failure.
 */

static struct sp_strv *fetch_lines(const struct evidence_ledger *ledger)
{
	struct sp_strv *lines = sp_strv_new();
	sp_val *record = ledger->record;
	const char *name = spv_has(record, "label") ? spv_to_str(spv_get(record, "label")) :
						      "the record";
	sp_val *entailed = evidence_guard_entailed_octets(ledger);
	sp_val *pairs = spv_list();
	const char *key;
	sp_val *item;

	if (!entailed)
		return NULL;

	if (spv_get(record, "octets"))
		sp_strv_push(lines, sp_fmt("- %s — a %s-octet record", name,
					   spv_to_str(spv_get(record, "octets"))));

	if (spv_get(record, "words")) {
		sp_val *width = spv_get(record, "word_width");

		sp_strv_push(lines,
			     sp_fmt("- %s — %s words%s", name, spv_to_str(spv_get(record, "words")),
				    spv_truthy(width) ? sp_fmt(" of %s bits each", spv_to_str(width)) :
						    ""));
	}

	SPV_DICT_FOREACH(ledger->octet_fields, key, item)
		spv_append(pairs, spv_list_of(2, spv_str(key), item));

	spv_sort(pairs, octet_order, NULL);

	SPV_LIST_FOREACH(pairs, item) {
		const char *field_key = spv_as_str(spv_at(item, 0));
		const sp_val *field = spv_at(item, 1);
		const char *label = spv_to_str(spv_get(field, "label"));
		sp_val *length = spv_get(field, "length");
		char *stated = const_cast<char*>(spv_truthy(length) ? sp_fmt(", length %s octets", spv_to_str(length)) :
						"");

		if (spv_get(field, "offset")) {
			sp_strv_push(lines, sp_fmt("- %s — octet offset %s%s", label,
						   spv_to_str(spv_get(field, "offset")), stated));
		} else if (spv_has(entailed, field_key)) {
			sp_val *interval = spv_get(entailed, field_key);

			sp_strv_push(lines, sp_fmt("- %s — octets %s..%s%s; the evidence gives no "
						   "offset for it, and this is the only interval "
						   "its stated length can occupy",
						   label, spv_to_str(spv_at(interval, 0)),
						   spv_to_str(spv_at(interval, 1)), stated));
		} else if (spv_truthy(length)) {
			sp_strv_push(lines, sp_fmt("- %s — length %s octets, given without an "
						   "octet offset",
						   label, spv_to_str(length)));
		}
	}

	SPV_LIST_FOREACH(sorted_values(ledger->word_fields, "word_index"), item)
		sp_strv_push(lines, sp_fmt("- %s — word %s", spv_to_str(spv_get(item, "label")),
					   spv_to_str(spv_get(item, "word_index"))));

	SPV_LIST_FOREACH(sorted_values(ledger->cell_fields, "column"), item)
		sp_strv_push(lines,
			     sp_fmt("- %s — the diagram prints bits %s..%s within this field's own "
				    "cell (page %s)",
				    spv_to_str(spv_get(item, "label")),
				    spv_to_str(spv_get(item, "msb")), spv_to_str(spv_get(item, "lsb")),
				    spv_to_str(spv_get(spv_get(item, "provenance"), "page"))));

	return lines;
}

/**
 * @brief Writes the octets no positioned component covers. Arithmetic, not an assignment.
 *
 * @param ledger  What the evidence established.
 * @param lines   Receives the observation, when there is one.
 * @return 0, or -1 with a pending error.
 */

static int octet_observations(const struct evidence_ledger *ledger, struct sp_strv *lines)
{
	sp_val *total_val = spv_get(ledger->record, "octets");
	struct sp_set *covered = sp_set_new();
	sp_val *entailed, *interval;
	const char *key;
	int64_t total, first = -1, last = -1, count = 0, at;

	if (!total_val)
		return 0;

	total = spv_as_int(total_val, 0);
	add_positioned(ledger, covered);
	entailed = evidence_guard_entailed_octets(ledger);

	if (!entailed)
		return -1;

	SPV_DICT_FOREACH(entailed, key, interval) {
		(void)key;

		for (at = spv_as_int(spv_at(interval, 0), 0);
		     at <= spv_as_int(spv_at(interval, 1), 0); at++)
			sp_set_add(covered, sp_fmt("%lld", (long long)at));
	}

	for (at = 0; at < total; at++) {
		if (sp_set_has(covered, sp_fmt("%lld", (long long)at)))
			continue;

		if (first < 0)
			first = at;

		last = at;
		count++;
	}

	if (!count || count == total)
		return 0;

	sp_strv_push(lines, sp_fmt("- octets %lld..%lld fall outside the components the evidence "
				   "positions.",
				   (long long)first, (long long)last));

	return 0;
}

/**
 * @brief Orders established fields by word, then from the highest bit down.
 *
 * @param a    One entry dict.
 * @param b    The other.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int established_order(const void *a, const void *b, void *ctx)
{
	sp_val *xi = spv_get(static_cast<const sp_val*>(a), "word_index"), *yi = spv_get(static_cast<const sp_val*>(b), "word_index");
	sp_val *xm = spv_get(static_cast<const sp_val*>(a), "msb"), *ym = spv_get(static_cast<const sp_val*>(b), "msb");
	int c = spv_cmp(spv_truthy(xi) ? xi : spv_int(0), spv_truthy(yi) ? yi : spv_int(0));

	if (c)
		return c;

	return spv_cmp(spv_int(-(spv_truthy(xm) ? spv_as_int(xm, 0) : 0)),
		       spv_int(-(spv_truthy(ym) ? spv_as_int(ym, 0) : 0)));
}

/**
 * @brief Orders [word index, ranges] pairs by word index.
 *
 * @param a    One pair.
 * @param b    The other.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int index_order(const void *a, const void *b, void *ctx)
{
	return spv_cmp(spv_at(static_cast<const sp_val*>(a), 0), spv_at(static_cast<const sp_val*>(b), 0));
}

/**
 * @brief Writes a grounded partial answer: what is established, what is not, and why.
 *
 * @param ledger      What the evidence established.
 * @param violations  What evidence_guard_validate() found; not read.
 * @return The rendering, several lines without a final newline; NULL with a
 *         pending error on failure.
 */

char *evidence_guard_safe_rendering(const struct evidence_ledger *ledger,
				    const sp_val *violations)
{
	struct sp_strv *lines = sp_strv_new();
	struct sp_strv *fetched = fetch_lines(ledger);
	struct sp_strv *observations = sp_strv_new();
	sp_val *claimed = spv_list();
	const char *key;
	sp_val *item, *pair;
	size_t i;

	if (!fetched)
		return NULL;

	if (spv_len(ledger->established) || fetched->len) {
		sp_val *ordered = spv_list();

		sp_strv_push(lines, "Established by the normative evidence:");
		sp_strv_extend(lines, fetched);

		SPV_DICT_FOREACH(ledger->established, key, item) {
			(void)key;
			spv_append(ordered, item);
		}

		spv_sort(ordered, established_order, NULL);

		SPV_LIST_FOREACH(ordered, item) {
			sp_val *index = spv_get(item, "word_index");

			sp_strv_push(lines, sp_fmt("- %s — bits %s..%s%s",
						   spv_to_str(spv_get(item, "label")),
						   spv_to_str(spv_get(item, "msb")),
						   spv_to_str(spv_get(item, "lsb")),
						   index ? sp_fmt(" of word %s", spv_to_str(index)) :
							   ""));
		}
	}

	if (spv_len(ledger->unresolved)) {
		sp_val *labels = spv_list();

		SPV_DICT_FOREACH(ledger->unresolved, key, item) {
			(void)key;
			spv_append(labels, item);
		}

		spv_sort(labels, NULL, NULL);
		sp_strv_push(lines, "");
		sp_strv_push(lines, "Unresolved:");

		SPV_LIST_FOREACH(labels, item)
			sp_strv_push(lines, sp_fmt("- %s — normative position and width are not "
						   "established.",
						   spv_to_str(item)));
	}

	SPV_DICT_FOREACH(ledger->established, key, item) {
		sp_val *index = spv_get(item, "word_index");
		sp_val *found = NULL;

		(void)key;

		SPV_LIST_FOREACH(claimed, pair) {
			if (spv_eq(spv_at(pair, 0), index)) {
				found = pair;
				break;
			}
		}

		if (!found) {
			found = spv_list_of(2, index, spv_list());
			spv_append(claimed, found);
		}

		spv_append(spv_at(found, 1),
			   spv_list_of(2, spv_get(item, "msb"), spv_get(item, "lsb")));
	}

	spv_sort(claimed, index_order, NULL);

	SPV_LIST_FOREACH(claimed, pair) {
		sp_val *index = spv_at(pair, 0);
		sp_val *width_val = spv_get(ledger->word_widths, spv_to_str(index));
		int64_t width, bit, first = -1, last = -1;
		struct sp_set *covered = sp_set_new();
		sp_val *range;

		if (!spv_truthy(width_val))
			continue;

		width = spv_as_int(width_val, 0);

		SPV_LIST_FOREACH(spv_at(pair, 1), range) {
			for (bit = spv_as_int(spv_at(range, 1), 0);
			     bit <= spv_as_int(spv_at(range, 0), 0); bit++)
				sp_set_add(covered, sp_fmt("%lld", (long long)bit));
		}

		for (bit = width - 1; bit >= 0; bit--) {
			if (sp_set_has(covered, sp_fmt("%lld", (long long)bit)))
				continue;

			if (first < 0)
				first = bit;

			last = bit;
		}

		if (first >= 0)
			sp_strv_push(observations,
				     sp_fmt("- word %s: bits %lld..%lld are currently unclaimed by "
					    "the established fields.",
					    spv_to_str(index), (long long)first, (long long)last));
	}

	if (octet_observations(ledger, observations) < 0)
		return NULL;

	if (observations->len) {
		sp_strv_push(lines, "");
		sp_strv_push(lines, "Arithmetic observation (not a normative assignment):");
		sp_strv_extend(lines, observations);
	}

	if (spv_len(ledger->unresolved)) {
		sp_strv_push(lines, "");
		sp_strv_push(lines, "Constraint: the available evidence does not establish that "
				    "any unresolved label occupies those bits, so no complete "
				    "structure definition can be produced from it.");
	}

	if (spv_len(ledger->cell_fields) > 1) {
		sp_strv_push(lines, "");
		sp_strv_push(lines, "Constraint: each range above is stated inside its own diagram "
				    "cell, and the cells are printed in separate columns. The "
				    "available evidence does not establish how those cells are "
				    "placed within an enclosing word, so it does not establish that "
				    "either field occupies the upper or the lower half of one.");
	}

	if (spv_len(ledger->sources)) {
		struct sp_strv *sources = sp_strv_new();

		for (i = 0; i < spv_len(ledger->sources); i++)
			sp_strv_push(sources, spv_to_str(spv_at(ledger->sources, (int64_t)i)));

		sp_strv_push(lines, "");
		sp_strv_push(lines, sp_cat("Sources: ", sp_join(", ", sources), NULL));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Tells which path allowed or refused every octet placement in the answer.
 *
 * Three outcomes: the evidence states the position; it does not, but the
 * established constraints leave exactly one interval the claim could occupy;
 * or neither, and the claim is rejected.
 *
 * @param answer  Answer to read; NULL reads as "".
 * @param ledger  What the evidence established.
 * @return A list of dicts: "label", "detail", "path", "reason" and "proof"
 *         (None unless the placement was entailed). NULL with a pending
 *         error on failure.
 */

sp_val *evidence_guard_explain(const char *answer, const struct evidence_ledger *ledger)
{
	sp_val *paths = octet_paths(readable(answer), ledger);
	sp_val *found = spv_list();
	sp_val *claim;

	if (!paths)
		return NULL;

	SPV_LIST_FOREACH(paths, claim)
		spv_append(found, spv_dict_of("label", spv_get(claim, "label"), "detail",
					      spv_get(claim, "detail"), "path",
					      spv_get(claim, "path"), "reason",
					      spv_get(claim, "reason"), "proof",
					      spv_get(claim, "proof"), NULL));

	return found;
}

/**
 * @brief Gives the answer, or a grounded replacement, plus what was found.
 *
 * @param answer  Answer to guard; handed back untouched, NULL included, when
 *                nothing is found.
 * @param ledger  What the evidence established.
 * @return The decision; NULL with a pending error on failure.
 */

struct evidence_guard_guard_result *evidence_guard_guard(const char *answer,
							 const struct evidence_ledger *ledger)
{
	struct evidence_guard_guard_result *result = SP_NEW(struct evidence_guard_guard_result);

	result->violations = evidence_guard_validate(answer, ledger);

	if (!result->violations)
		return NULL;

	result->answer = answer;

	if (!spv_len(result->violations))
		return result;

	result->answer = evidence_guard_safe_rendering(ledger, result->violations);

	if (!result->answer)
		return NULL;

	result->replaced = true;

	return result;
}
