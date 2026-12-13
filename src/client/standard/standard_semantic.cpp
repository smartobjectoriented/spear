/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Semantic bitfield structure derived from human-approved geometry: a field's
 * position comes from the label's own stated range, else from a projection or
 * a normative rule, else from the ruler it covers, and a definition exists
 * only when a person approved the candidate it came from against the current
 * corpus, layout and structure.
 */

#include <client/standard/standard_semantic.h>

#include <common/sp.h>
#include <common/sp_re.h>
#include <common/sp_time.h>
#include <client/standard/standard_prose_range.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_stated_range.h>
#include <client/standard/standard_structure.h>
#include <client/standard/standard_subfield_assignment.h>
#include <client/standard/standard_value_pair.h>
#include <client/standard/standard_word_association.h>

SP_EXC_DEFINE(StandardSemanticError, RuntimeError);

const enum span_role standard_semantic_promoting_roles[2] = { SPAN_ROLE_FIELD,
							      SPAN_ROLE_RESERVED };

/**
 * @brief Gives the verdicts that approve a promotion.
 *
 * @return "PASS" and "ACCEPTABLE_WARNING"; shared, never modified.
 */

const Strv *standard_semantic_approving_verdicts(void)
{
	static Strv *verdicts;

	if (!verdicts)
		verdicts = Strv::of("PASS", "ACCEPTABLE_WARNING", NULL);

	return verdicts;
}

/**
 * @brief Gives the pattern of a reviewer name that is an assistant's.
 *
 * A review recorded by the assistant is evidence for a person, never a
 * substitute for one: these identities can never approve a promotion. The
 * pattern is anchored at the start and ignores case.
 *
 * @return The compiled pattern; shared, never modified.
 */

const Re *standard_semantic_assistant_identity(void)
{
	return Re::compile("^(?:claude|assistant|model|gpt|llm)\\b", SP_RE_I);
}

/**
 * @brief Gives the serialized name of a bit order.
 *
 * @param order  Bit order.
 * @return "MSB_TO_LSB", "LSB_TO_MSB" or "UNKNOWN".
 */

const char *bit_order_str(enum bit_order order)
{
	switch (order) {
	case BIT_ORDER_MSB_TO_LSB:
		return "MSB_TO_LSB";
	case BIT_ORDER_LSB_TO_MSB:
		return "LSB_TO_MSB";
	default:
		return "UNKNOWN";
	}
}

/** @brief Names of the span roles, in enum order. */

static const char *const span_role_names[] = { "FIELD",   "RESERVED", "STRUCTURAL_LABEL",
					       "ROW_LABEL", "IGNORE", "UNKNOWN" };

/**
 * @brief Gives the serialized name of a span role.
 *
 * @param role  Span role.
 * @return The role's name, spelled as its enumerator without the prefix.
 */

const char *span_role_str(enum span_role role)
{
	return span_role_names[role];
}

/**
 * @brief Reads a span role from its serialized name.
 *
 * @param text  Name of a role; NULL names none.
 * @param role  Receives the role; may be NULL when only the test is wanted.
 * @return true when @p text names a role.
 */

bool span_role_parse(const char *text, enum span_role *role)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(span_role_names); i++) {
		if (sp_streq(text, span_role_names[i])) {
			if (role)
				*role = (enum span_role)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Gives the serialized name of a semantic role.
 *
 * @param role  Semantic role.
 * @return "FIELD" or "RESERVED".
 */

const char *semantic_role_str(enum semantic_role role)
{
	return role == SEMANTIC_ROLE_RESERVED ? "RESERVED" : "FIELD";
}

/**
 * @brief Gives the serialized name of a position source.
 *
 * @param source  Position source.
 * @return The source's name, spelled as its enumerator without the prefix.
 */

const char *position_source_str(enum position_source source)
{
	switch (source) {
	case POSITION_SOURCE_STATED_RANGE:
		return "STATED_RANGE";
	case POSITION_SOURCE_VALUE_LOCAL_PROJECTION:
		return "VALUE_LOCAL_PROJECTION";
	case POSITION_SOURCE_NORMATIVE_SUBFIELD_PROJECTION:
		return "NORMATIVE_SUBFIELD_PROJECTION";
	case POSITION_SOURCE_NORMATIVE_PROSE_RANGE:
		return "NORMATIVE_PROSE_RANGE";
	case POSITION_SOURCE_GEOMETRIC_RULER:
		return "GEOMETRIC_RULER";
	default:
		return "UNKNOWN";
	}
}

/**
 * @brief Gives the serialized name of a resolution completeness.
 *
 * @param completeness  Completeness.
 * @return "COMPLETE" or "PARTIAL".
 */

const char *definition_completeness_str(enum definition_completeness completeness)
{
	return completeness == DEFINITION_COMPLETENESS_PARTIAL ? "PARTIAL" : "COMPLETE";
}

/**
 * @brief Gives the serialized name of a structural completeness.
 *
 * @param completeness  Completeness.
 * @return "STRUCTURALLY_COMPLETE" or "STRUCTURALLY_INCOMPLETE".
 */

const char *structural_completeness_str(enum structural_completeness completeness)
{
	return completeness == STRUCTURAL_COMPLETENESS_STRUCTURALLY_INCOMPLETE
		       ? "STRUCTURALLY_INCOMPLETE"
		       : "STRUCTURALLY_COMPLETE";
}

/**
 * @brief Gives the serialized name of an unresolved cause.
 *
 * @param cause  Cause.
 * @return "NO_DETERMINISTIC_RANGE" or "VALUE_LOCAL_DEFERRED".
 */

const char *unresolved_cause_str(enum unresolved_cause cause)
{
	return cause == UNRESOLVED_CAUSE_VALUE_LOCAL_DEFERRED ? "VALUE_LOCAL_DEFERRED"
							      : "NO_DETERMINISTIC_RANGE";
}

/**
 * @brief Gives the current time, UTC, to the second, in ISO 8601.
 *
 * @return The timestamp.
 */

static __attribute__((unused)) char *now(void)
{
	return Datetime::now_iso(true, "seconds");
}

/* ------------------------------------------------------------------------ */
/* Small value helpers                                                       */
/* ------------------------------------------------------------------------ */

/**
 * @brief Gives a string value, or None for NULL.
 *
 * @param s  Text, or NULL.
 * @return The value; NULL for None.
 */

static sp_val *str_or_none(const char *s)
{
	return s ? spv_str(s) : NULL;
}

/**
 * @brief Gives the list of the integers of a half-open range.
 *
 * @param start  First integer.
 * @param stop   Integer after the last.
 * @return A list of int, empty when stop <= start.
 */

static sp_val *int_range(int64_t start, int64_t stop)
{
	sp_val *out = spv_list();
	int64_t i;

	for (i = start; i < stop; i++)
		spv_append(out, spv_int(i));

	return out;
}

/**
 * @brief Gives the integers of a list as a sorted array.
 *
 * @param list  List of int.
 * @param n     Receives the number of integers.
 * @return The integers, ascending.
 */

static int64_t *sorted_ints(const sp_val *list, size_t *n)
{
	size_t len = spv_len(list), i, j;
	int64_t *values = static_cast<int64_t*>(sp_alloc_atomic(sizeof(int64_t) * (len ? len : 1)));

	for (i = 0; i < len; i++) {
		int64_t v = spv_as_int(spv_at(list, (int64_t)i), 0);

		for (j = i; j > 0 && values[j - 1] > v; j--)
			values[j] = values[j - 1];

		values[j] = v;
	}

	*n = len;

	return values;
}

/**
 * @brief Tells whether a list of int holds a given integer.
 *
 * @param list   List of int.
 * @param value  Integer to look for.
 * @return true when it is there.
 */

static bool has_int(const sp_val *list, int64_t value)
{
	size_t i;

	for (i = 0; i < spv_len(list); i++) {
		if (spv_as_int(spv_at(list, (int64_t)i), 0) == value)
			return true;
	}

	return false;
}

/**
 * @brief Tells whether every integer of one list is in another.
 *
 * @param a  List of int.
 * @param b  List of int.
 * @return true when set(a) <= set(b).
 */

static bool ints_subset(const sp_val *a, const sp_val *b)
{
	size_t i;

	for (i = 0; i < spv_len(a); i++) {
		if (!has_int(b, spv_as_int(spv_at(a, (int64_t)i), 0)))
			return false;
	}

	return true;
}

/**
 * @brief Gives the largest or the smallest integer of a non-empty list.
 *
 * @param list     List of int, not empty.
 * @param largest  true for the maximum, false for the minimum.
 * @return The extreme value.
 */

static int64_t int_extreme(const sp_val *list, bool largest)
{
	size_t n;
	int64_t *values = sorted_ints(list, &n);

	return largest ? values[n - 1] : values[0];
}

/**
 * @brief Gives the text form of a value, None for NULL.
 *
 * @param v  Value.
 * @return A string as it is, any other value as its literal form.
 */

static const char *text_of(const sp_val *v)
{
	return spv_is_str(v) ? spv_as_str(v) : spv_to_str(v);
}

/**
 * @brief Adds the integers of a range to a set of integers kept as text.
 *
 * @param set  Set to extend.
 * @param lsb  Lowest integer.
 * @param msb  Highest integer.
 * @return true when one of them was already in the set.
 */

static bool add_bits(Set *set, int64_t lsb, int64_t msb)
{
	bool clash = false;
	int64_t bit;

	for (bit = lsb; bit <= msb; bit++) {
		if (!Set::add(set, sp_int_str(bit)))
			clash = true;
	}

	return clash;
}

/**
 * @brief Tells whether a range of integers meets a set of integers kept as text.
 *
 * @param set  Set to test.
 * @param lsb  Lowest integer.
 * @param msb  Highest integer.
 * @return true when one of them is in the set.
 */

static bool meets_bits(const Set *set, int64_t lsb, int64_t msb)
{
	int64_t bit;

	for (bit = lsb; bit <= msb; bit++) {
		if (Set::has(set, sp_int_str(bit)))
			return true;
	}

	return false;
}

/**
 * @brief Gives the strings of a list without repeats, first occurrence kept.
 *
 * @param v  Strings.
 * @return The distinct strings, in order.
 */

static Strv *dedupe(const Strv *v)
{
	return Strv::unique(v);
}

/* ------------------------------------------------------------------------ */
/* Human approval                                                            */
/* ------------------------------------------------------------------------ */

/**
 * @brief Creates an empty approval.
 *
 * The caller fills the fields in, then calls
 * StandardBitfieldApproval::validate() before using the approval.
 *
 * @return A zeroed approval with no span role, no reviewed link and the
 *         schema version STANDARD_SEMANTIC_APPROVAL_SCHEMA_VERSION.
 */

StandardBitfieldApproval *StandardBitfieldApproval::create()
{
	StandardBitfieldApproval *self = SP_NEW(StandardBitfieldApproval);

	self->span_roles = Strv::create();
	self->schema_version = STANDARD_SEMANTIC_APPROVAL_SCHEMA_VERSION;
	self->reviewed_links = Vec::create();

	return self;
}

/**
 * @brief Checks an approval as its construction requires.
 *
 * @return 0 when the approval is well formed; -1 with a pending error otherwise.
 * @exception StandardSemanticError when the candidate id or the structure
 *            fingerprint is malformed, the verdict or a span role is unknown,
 *            the reviewer is missing or is an assistant identity, the schema
 *            version is newer than this build, or a link is reviewed twice.
 */

int StandardBitfieldApproval::validate() const
{
	Set *seen = Set::create();
	size_t i;

	if (!Re::fullmatch_p("^bit-[0-9a-f]{16}$", 0, sp_or(this->candidate_id, "")))
		return SP_RAISE_INT(&StandardSemanticError, "malformed bitfield candidate id");

	if (!(sp_streq(this->verdict, "PASS") || sp_streq(this->verdict, "ACCEPTABLE_WARNING") ||
	      sp_streq(this->verdict, "FAIL") || sp_streq(this->verdict, "NEEDS_FOLLOWUP")))
		return SP_RAISE_INT(&StandardSemanticError, "unknown verdict %s",
				    sp_repr(sp_or(this->verdict, "")));

	if (!Re::fullmatch_p("^[0-9a-f]{64}$", 0, sp_or(this->structure_fingerprint, "")))
		return SP_RAISE_INT(&StandardSemanticError,
				    "approval must name a structure fingerprint");

	if (sp_empty(this->reviewer) || !*sp_strip(this->reviewer))
		return SP_RAISE_INT(&StandardSemanticError, "approval must name a reviewer");

	/* An assistant pass is recorded elsewhere; it cannot approve. */

	if (standard_semantic_assistant_identity()->match(sp_strip(this->reviewer)))
		return SP_RAISE_INT(&StandardSemanticError,
				    "an assistant identity cannot approve a semantic promotion");

	for (i = 0; i < this->span_roles->len; i++) {
		if (!span_role_parse(this->span_roles->items[i], NULL))
			return SP_RAISE_INT(&StandardSemanticError, "unknown span role %s",
					    sp_repr(this->span_roles->items[i]));
	}

	if (this->schema_version > STANDARD_SEMANTIC_APPROVAL_SCHEMA_VERSION)
		return SP_RAISE_INT(&StandardSemanticError,
				    "approval schema v%lld is newer than this build",
				    (long long)this->schema_version);

	for (i = 0; i < this->reviewed_links->len; i++) {
		const StandardReviewedLink *link = static_cast<const StandardReviewedLink*>(this->reviewed_links->items[i]);

		if (!Set::add(seen, link->link_fingerprint))
			return SP_RAISE_INT(&StandardSemanticError,
					    "a link is reviewed twice in one approval");
	}

	return 0;
}

/**
 * @brief Gives the links the reviewer accepted.
 *
 * @param self  Approval.
 * @return Vector of StandardReviewedLink *, in review order.
 */

Vec *
standard_bitfield_approval_accepted_links(const StandardBitfieldApproval *self)
{
	Vec *out = Vec::create();
	size_t i;

	for (i = 0; i < self->reviewed_links->len; i++) {
		StandardReviewedLink *link = static_cast<StandardReviewedLink*>(self->reviewed_links->items[i]);

		if (link->accepted)
			out->push(link);
	}

	return out;
}

/**
 * @brief Finds the reviewer's decision about the link positioning one cell.
 *
 * @param self     Approval.
 * @param cell_id  Cell a link positions.
 * @return The first reviewed link targeting the cell; NULL when the approval
 *         reviews none.
 */

StandardReviewedLink *
standard_bitfield_approval_reviewed(const StandardBitfieldApproval *self,
				    const char *cell_id)
{
	size_t i;

	for (i = 0; i < self->reviewed_links->len; i++) {
		StandardReviewedLink *link = static_cast<StandardReviewedLink*>(self->reviewed_links->items[i]);

		if (sp_streq(link->target_cell_id, cell_id))
			return link;
	}

	return NULL;
}

/**
 * @brief Tells whether the verdict approves the promotion.
 *
 * @return true when the verdict is one of standard_semantic_approving_verdicts().
 */

bool StandardBitfieldApproval::approves() const
{
	return standard_semantic_approving_verdicts()->contains(this->verdict);
}

/**
 * @brief Serializes an approval.
 *
 * @return A dict with one key per field, in declaration order; the reviewed
 *         links are serialized too.
 */

sp_val *StandardBitfieldApproval::to_val() const
{
	sp_val *links = spv_list();
	size_t i;

	for (i = 0; i < this->reviewed_links->len; i++)
		spv_append(links, (static_cast<const StandardReviewedLink*>(this->reviewed_links->items[i]))->to_val());

	return spv_dict_of("candidate_id", spv_str(this->candidate_id),
			   "verdict", spv_str(this->verdict),
			   "reviewer", spv_str(this->reviewer),
			   "reviewed_at", spv_str(this->reviewed_at),
			   "structure_fingerprint", spv_str(this->structure_fingerprint),
			   "span_roles", spv_from_strv(this->span_roles),
			   "packet_identity", str_or_none(this->packet_identity),
			   "notes", str_or_none(this->notes),
			   "schema_version", spv_int(this->schema_version),
			   "reviewed_links", links,
			   "review_evidence_fingerprint",
			   str_or_none(this->review_evidence_fingerprint),
			   "event_id", str_or_none(this->event_id),
			   "supersedes", str_or_none(this->supersedes), NULL);
}

/**
 * @brief Names the type of a value as the error messages of the original do.
 *
 * @param v  Value.
 * @return "NoneType", "int", "str", "list", "dict", ...
 */

static const char *type_name(const sp_val *v)
{
	if (spv_is_none(v))
		return "NoneType";

	if (spv_is_bool(v))
		return "bool";

	if (spv_is_int(v))
		return "int";

	if (spv_is_float(v))
		return "float";

	if (spv_is_str(v))
		return "str";

	if (spv_is_list(v))
		return "list";

	if (spv_is_dict(v))
		return "dict";

	return "object";
}

/**
 * @brief Raises the error a malformed approval record gives.
 *
 * @param detail  What was wrong, as the underlying error words it.
 * @return NULL, with StandardSemanticError pending.
 */

static void *malformed(const char *detail)
{
	return sp_raise(&StandardSemanticError, "malformed approval: %s", detail);
}

/**
 * @brief Reads a required key of an approval record as text.
 *
 * @param raw  Approval record.
 * @param key  Key to read.
 * @param out  Receives the text form of the value.
 * @return true; false with StandardSemanticError pending when the key is absent.
 */

static bool required_text(const sp_val *raw, const char *key, const char **out)
{
	if (!spv_has(raw, key)) {
		malformed(sp_repr(key));
		return false;
	}

	*out = text_of(spv_get(raw, key));

	return true;
}

/**
 * @brief Reads an optional key of an approval record as text.
 *
 * @param raw  Approval record.
 * @param key  Key to read.
 * @return The text form of the value; NULL when it is absent or falsy.
 */

static const char *optional_text(const sp_val *raw, const char *key)
{
	sp_val *value = spv_get(raw, key);

	return spv_truthy(value) ? text_of(value) : NULL;
}

/**
 * @brief Gives the items of an iterable key of an approval record.
 *
 * A string iterates over its characters; an absent key gives no item.
 *
 * @param raw  Approval record.
 * @param key  Key to read.
 * @return A list; NULL with StandardSemanticError pending when the value is
 *         not iterable.
 */

static sp_val *items_of(const sp_val *raw, const char *key)
{
	sp_val *value = spv_get(raw, key), *out;
	const char *p;

	if (!spv_has(raw, key))
		return spv_list();

	if (spv_is_list(value))
		return value;

	if (spv_is_dict(value))
		return spv_from_strv(spv_keys(value));

	if (!spv_is_str(value))
		return static_cast<sp_val*>(malformed(sp_fmt("'%s' object is not iterable", type_name(value))));

	out = spv_list();

	for (p = spv_as_str(value); *p;) {
		const char *start = p;

		sp_utf8_next(&p);
		spv_append(out, spv_str(sp_strndup(start, (size_t)(p - start))));
	}

	return out;
}

/**
 * @brief Reads an approval back from its serialized form, and validates it.
 *
 * A record written before links existed has no "schema_version" and reads as
 * version 1 with no reviewed link. Empty optional strings read as absent.
 *
 * @param raw  Dict written by StandardBitfieldApproval::to_val().
 * @return The approval; NULL with a pending error on failure.
 * @exception StandardSemanticError when a required key is missing, a value
 *            has the wrong type, a reviewed link is malformed, or the
 *            approval does not validate.
 */

StandardBitfieldApproval *StandardBitfieldApproval::from_val(const sp_val *raw)
{
	StandardBitfieldApproval *self = StandardBitfieldApproval::create();
	sp_val *roles, *links, *item, *version;

	if (!required_text(raw, "candidate_id", &self->candidate_id) ||
	    !required_text(raw, "verdict", &self->verdict) ||
	    !required_text(raw, "reviewer", &self->reviewer) ||
	    !required_text(raw, "reviewed_at", &self->reviewed_at) ||
	    !required_text(raw, "structure_fingerprint", &self->structure_fingerprint))
		return NULL;

	roles = items_of(raw, "span_roles");

	if (!roles)
		return NULL;

	SPV_LIST_FOREACH(roles, item)
		self->span_roles->push(text_of(item));

	self->packet_identity = optional_text(raw, "packet_identity");
	self->notes = optional_text(raw, "notes");

	/*
	 * A record written before links existed reviewed none, and says so; it
	 * is never read as having accepted one.
	 */

	version = spv_get(raw, "schema_version");

	if (!spv_has(raw, "schema_version")) {
		self->schema_version = 1;
	} else if (spv_is_int(version) || spv_is_bool(version)) {
		self->schema_version = spv_as_int(version, 0);
	} else if (spv_is_float(version)) {
		self->schema_version = (int64_t)spv_as_float(version, 0);
	} else if (spv_is_str(version)) {
		if (!sp_parse_int(spv_as_str(version), &self->schema_version))
			return static_cast<StandardBitfieldApproval*>(sp_raise(&ValueError, "invalid literal for int() with base 10: %s",
					sp_repr(spv_as_str(version))));
	} else {
		return static_cast<StandardBitfieldApproval*>(malformed(sp_fmt("int() argument must be a string, a bytes-like object "
					"or a real number, not '%s'",
					type_name(version))));
	}

	links = items_of(raw, "reviewed_links");

	if (!links)
		return NULL;

	SPV_LIST_FOREACH(links, item) {
		StandardReviewedLink *link = StandardReviewedLink::from_val(item);

		if (!link) {
			if (sp_err_is(&KeyError) || sp_err_is(&TypeError) ||
			    sp_err_is(&ProseRangeError)) {
				const char *detail = sp_strdup(sp_err_msg());

				sp_err_clear();

				return static_cast<StandardBitfieldApproval*>(malformed(detail));
			}

			return NULL;
		}

		self->reviewed_links->push(link);
	}

	self->review_evidence_fingerprint = optional_text(raw, "review_evidence_fingerprint");
	self->event_id = optional_text(raw, "event_id");
	self->supersedes = optional_text(raw, "supersedes");

	if (self->validate() < 0)
		return NULL;

	return self;
}

/* ------------------------------------------------------------------------ */
/* Semantic types                                                            */
/* ------------------------------------------------------------------------ */

/**
 * @brief Creates an empty field definition.
 *
 * @return A zeroed field with empty lists, a word association from the
 *         geometric row, a position from the geometric ruler and word-local
 *         coordinates.
 */

StandardFieldDefinition *StandardFieldDefinition::create()
{
	StandardFieldDefinition *self = SP_NEW(StandardFieldDefinition);

	self->covered_bit_labels = spv_list();
	self->source_cell_ids = Strv::create();
	self->supporting_source_ids = Strv::create();
	self->provenance_grades = Strv::create();
	self->word_association_source = ASSOCIATION_SOURCE_GEOMETRIC_ROW;
	self->position_source = POSITION_SOURCE_GEOMETRIC_RULER;
	self->coordinate_domain = COORDINATE_DOMAIN_WORD_LOCAL;
	self->warnings = Strv::create();

	return self;
}

/**
 * @brief Tells whether the field's own label states bits in value coordinates.
 *
 * @return true when the coordinate domain is value-local.
 */

bool StandardFieldDefinition::value_local() const
{
	return this->coordinate_domain == COORDINATE_DOMAIN_VALUE_LOCAL;
}

/**
 * @brief Serializes a field definition.
 *
 * @return A dict with one key per field, in declaration order, enums by name.
 */

sp_val *StandardFieldDefinition::to_val() const
{
	sp_val *d = spv_dict();

	spv_set_str(d, "field_id", this->field_id);
	spv_set_str(d, "label", this->label);
	spv_set_str(d, "display_label", this->display_label);
	spv_set_str(d, "normalized_identifier", this->normalized_identifier);
	spv_set_str(d, "semantic_role", semantic_role_str(this->semantic_role));
	spv_set(d, "word_index", this->word_index);
	spv_set_int(d, "msb", this->msb);
	spv_set_int(d, "lsb", this->lsb);
	spv_set_int(d, "width", this->width);
	spv_set(d, "covered_bit_labels", spv_copy(this->covered_bit_labels));
	spv_set(d, "source_cell_ids", spv_from_strv(this->source_cell_ids));
	spv_set(d, "supporting_source_ids", spv_from_strv(this->supporting_source_ids));
	spv_set(d, "provenance_grades", spv_from_strv(this->provenance_grades));
	spv_set(d, "word_label", str_or_none(this->word_label));
	spv_set_str(d, "word_association_source",
		    association_source_str(this->word_association_source));
	spv_set(d, "normative_source_id", str_or_none(this->normative_source_id));
	spv_set(d, "normative_link_fingerprint", str_or_none(this->normative_link_fingerprint));
	spv_set_str(d, "position_source", position_source_str(this->position_source));
	spv_set(d, "stated_range_text", str_or_none(this->stated_range_text));
	spv_set(d, "stated_range_syntax", str_or_none(this->stated_range_syntax));
	spv_set_bool(d, "geometry_conflict", this->geometry_conflict);
	spv_set(d, "geometry_msb", this->geometry_msb);
	spv_set(d, "geometry_lsb", this->geometry_lsb);
	spv_set_str(d, "coordinate_domain", coordinate_domain_str(this->coordinate_domain));
	spv_set(d, "declared_msb", this->declared_msb);
	spv_set(d, "declared_lsb", this->declared_lsb);
	spv_set(d, "value_group_id", str_or_none(this->value_group_id));
	spv_set(d, "value_width", this->value_width);
	spv_set(d, "segment_index", this->segment_index);
	spv_set(d, "segment_count", this->segment_count);
	spv_set(d, "projection_source", str_or_none(this->projection_source));
	spv_set(d, "packing_group_id", str_or_none(this->packing_group_id));
	spv_set(d, "packing_slot", str_or_none(this->packing_slot));
	spv_set(d, "projection_reference", str_or_none(this->projection_reference));
	spv_set(d, "warnings", spv_from_strv(this->warnings));

	return d;
}

/**
 * @brief Creates an empty unresolved label.
 *
 * @return A zeroed label with no declared range.
 */

StandardUnresolvedLabel *StandardUnresolvedLabel::create()
{
	StandardUnresolvedLabel *self = SP_NEW(StandardUnresolvedLabel);

	self->cause = UNRESOLVED_CAUSE_NO_DETERMINISTIC_RANGE;

	return self;
}

/**
 * @brief Serializes an unresolved label.
 *
 * @return A dict with one key per field, the cause by name.
 */

sp_val *StandardUnresolvedLabel::to_val() const
{
	return spv_dict_of("label", spv_str(this->label), "cell_id", spv_str(this->cell_id),
			   "cause", spv_str(unresolved_cause_str(this->cause)),
			   "declared_msb", this->declared_msb, "declared_lsb", this->declared_lsb,
			   NULL);
}

/**
 * @brief Creates an empty unresolved word.
 *
 * @return A zeroed word with empty lists.
 */

StandardUnresolvedWord *StandardUnresolvedWord::create()
{
	StandardUnresolvedWord *self = SP_NEW(StandardUnresolvedWord);

	self->unpositioned_labels = Strv::create();
	self->supporting_source_ids = Strv::create();
	self->unresolved_labels = Vec::create();

	return self;
}

/**
 * @brief Gives the distinct causes of a word's unresolved labels.
 *
 * @return The cause names, sorted.
 */

Strv *StandardUnresolvedWord::causes() const
{
	Set *causes = Set::create();
	size_t i;

	for (i = 0; i < this->unresolved_labels->len; i++) {
		const StandardUnresolvedLabel *item = static_cast<const StandardUnresolvedLabel*>(this->unresolved_labels->items[i]);

		Set::add(causes, unresolved_cause_str(item->cause));
	}

	return causes->sorted();
}

/**
 * @brief Serializes an unresolved word.
 *
 * @return A dict with one key per field, then "causes".
 */

sp_val *StandardUnresolvedWord::to_val() const
{
	sp_val *labels = spv_list();
	size_t i;

	for (i = 0; i < this->unresolved_labels->len; i++)
		spv_append(labels, (static_cast<const StandardUnresolvedLabel*>(this->unresolved_labels->items[i]))->to_val());

	return spv_dict_of("word_index", this->word_index,
			   "word_label", str_or_none(this->word_label),
			   "unpositioned_labels", spv_from_strv(this->unpositioned_labels),
			   "supporting_source_ids", spv_from_strv(this->supporting_source_ids),
			   "field_count", spv_int(this->field_count),
			   "unresolved_labels", labels,
			   "causes", spv_from_strv(this->causes()), NULL);
}

/**
 * @brief Creates an empty bitfield definition.
 *
 * @return A zeroed definition with empty lists, complete in both senses, and
 *         an empty semantic fingerprint.
 */

StandardBitfieldDefinition *StandardBitfieldDefinition::create()
{
	StandardBitfieldDefinition *self = SP_NEW(StandardBitfieldDefinition);

	self->pages = spv_list();
	self->visible_bit_labels = spv_list();
	self->fields = Vec::create();
	self->supporting_source_ids = Strv::create();
	self->completeness = DEFINITION_COMPLETENESS_COMPLETE;
	self->structural_completeness = STRUCTURAL_COMPLETENESS_STRUCTURALLY_COMPLETE;
	self->unresolved_words = Vec::create();
	self->warnings = Strv::create();
	self->semantic_fingerprint = "";

	return self;
}

/**
 * @brief Serializes a bitfield definition.
 *
 * @return A dict with one key per field, in declaration order, enums by name
 *         and nested definitions serialized.
 */

sp_val *StandardBitfieldDefinition::to_val() const
{
	sp_val *d = spv_dict(), *fields = spv_list(), *words = spv_list();
	size_t i;

	for (i = 0; i < this->fields->len; i++)
		spv_append(fields, (static_cast<const StandardFieldDefinition*>(this->fields->items[i]))->to_val());

	for (i = 0; i < this->unresolved_words->len; i++)
		spv_append(words, (static_cast<const StandardUnresolvedWord*>(this->unresolved_words->items[i]))->to_val());

	spv_set_int(d, "schema_version", this->schema_version);
	spv_set_str(d, "definition_id", this->definition_id);
	spv_set_str(d, "standard_id", this->standard_id);
	spv_set_str(d, "revision", this->revision);
	spv_set_str(d, "corpus_fingerprint", this->corpus_fingerprint);
	spv_set_str(d, "layout_fingerprint", this->layout_fingerprint);
	spv_set_str(d, "structure_fingerprint", this->structure_fingerprint);
	spv_set_str(d, "semantic_model_version", this->semantic_model_version);
	spv_set_str(d, "source_bitfield_candidate_id", this->source_bitfield_candidate_id);
	spv_set_str(d, "source_table_id", this->source_table_id);
	spv_set(d, "pages", spv_copy(this->pages));
	spv_set_str(d, "bit_order", bit_order_str(this->bit_order));
	spv_set(d, "visible_bit_labels", spv_copy(this->visible_bit_labels));
	spv_set(d, "fields", fields);
	spv_set(d, "supporting_source_ids", spv_from_strv(this->supporting_source_ids));
	spv_set_str(d, "approved_by", this->approved_by);
	spv_set_str(d, "approved_at", this->approved_at);
	spv_set_str(d, "approval_verdict", this->approval_verdict);
	spv_set_str(d, "provenance_status", this->provenance_status);
	spv_set_str(d, "completeness", definition_completeness_str(this->completeness));
	spv_set_str(d, "structural_completeness",
		    structural_completeness_str(this->structural_completeness));
	spv_set(d, "unresolved_words", words);
	spv_set_int(d, "unresolved_field_count", this->unresolved_field_count);
	spv_set(d, "warnings", spv_from_strv(this->warnings));
	spv_set_str(d, "semantic_fingerprint", this->semantic_fingerprint);

	return d;
}

/**
 * @brief Creates an empty packet definition.
 *
 * @return A zeroed packet with empty lists.
 */

StandardPacketDefinition *StandardPacketDefinition::create()
{
	StandardPacketDefinition *self = SP_NEW(StandardPacketDefinition);

	self->bitfield_definition_ids = Strv::create();
	self->supporting_source_ids = Strv::create();

	return self;
}

/**
 * @brief Serializes a packet definition.
 *
 * @return A dict with one key per field, in declaration order.
 */

sp_val *StandardPacketDefinition::to_val() const
{
	return spv_dict_of("schema_version", spv_int(this->schema_version),
			   "packet_id", spv_str(this->packet_id),
			   "standard_id", spv_str(this->standard_id),
			   "revision", spv_str(this->revision),
			   "identity", spv_str(this->identity),
			   "bitfield_definition_ids", spv_from_strv(this->bitfield_definition_ids),
			   "supporting_source_ids", spv_from_strv(this->supporting_source_ids),
			   "approved_by", spv_str(this->approved_by),
			   "approved_at", spv_str(this->approved_at), NULL);
}

/**
 * @brief Creates an empty semantic set.
 *
 * @return A set with no bitfield, no packet and nothing blocked.
 */

StandardSemanticSet *StandardSemanticSet::create()
{
	StandardSemanticSet *self = SP_NEW(StandardSemanticSet);

	self->bitfields = Vec::create();
	self->packets = Vec::create();
	self->blocked = spv_list();

	return self;
}

/**
 * @brief Serializes the bitfield definitions of a set.
 *
 * @param bitfields  Vector of StandardBitfieldDefinition *.
 * @return A list of their dicts.
 */

static sp_val *bitfields_to_val(const Vec *bitfields)
{
	sp_val *out = spv_list();
	size_t i;

	for (i = 0; i < bitfields->len; i++)
		spv_append(out, (static_cast<const StandardBitfieldDefinition*>(bitfields->items[i]))->to_val());

	return out;
}

/**
 * @brief Serializes the packet definitions of a set.
 *
 * @param packets  Vector of StandardPacketDefinition *.
 * @return A list of their dicts.
 */

static sp_val *packets_to_val(const Vec *packets)
{
	sp_val *out = spv_list();
	size_t i;

	for (i = 0; i < packets->len; i++)
		spv_append(out, (static_cast<const StandardPacketDefinition*>(packets->items[i]))->to_val());

	return out;
}

/**
 * @brief Serializes a semantic set.
 *
 * @return A dict with "bitfields", "packets" and "blocked".
 */

sp_val *StandardSemanticSet::to_val() const
{
	sp_val *blocked = spv_list(), *item;

	SPV_LIST_FOREACH(this->blocked, item)
		spv_append(blocked, spv_copy(item));

	return spv_dict_of("bitfields", bitfields_to_val(this->bitfields),
			   "packets", packets_to_val(this->packets), "blocked", blocked, NULL);
}

/**
 * @brief Identifies a semantic set by its content.
 *
 * @param semantics  Semantic set.
 * @return SHA-256, in hex, of the canonical JSON of the schema version, the
 *         model version, the bitfields and the packets.
 */

char *standard_semantic_semantic_fingerprint(const StandardSemanticSet *semantics)
{
	return standard_schema_sha256_json(spv_dict_of(
		"semantic_schema_version", spv_int(STANDARD_SEMANTIC_SEMANTIC_SCHEMA_VERSION),
		"semantic_model_version", spv_str(STANDARD_SEMANTIC_SEMANTIC_MODEL_VERSION),
		"bitfields", bitfields_to_val(semantics->bitfields),
		"packets", packets_to_val(semantics->packets), NULL));
}

/* ------------------------------------------------------------------------ */
/* Derivation                                                                */
/* ------------------------------------------------------------------------ */

/**
 * @brief Reads the ordering off the ruler itself, never assuming left is the msb.
 *
 * @param labels  List of int: the visible ruler labels, left to right.
 * @return MSB_TO_LSB when every step is -1, LSB_TO_MSB when every step is +1,
 *         UNKNOWN otherwise or with fewer than two labels.
 */

enum bit_order standard_semantic_bit_order_of(const sp_val *labels)
{
	size_t n = spv_len(labels), i;
	bool all_down = true, all_up = true;

	if (n < 2)
		return BIT_ORDER_UNKNOWN;

	for (i = 1; i < n; i++) {
		int64_t step = spv_as_int(spv_at(labels, (int64_t)i), 0) -
			       spv_as_int(spv_at(labels, (int64_t)i - 1), 0);

		all_down = all_down && step == -1;
		all_up = all_up && step == 1;
	}

	if (all_down)
		return BIT_ORDER_MSB_TO_LSB;

	if (all_up)
		return BIT_ORDER_LSB_TO_MSB;

	return BIT_ORDER_UNKNOWN;
}

/**
 * @brief Gives a label as an identifier: convenience metadata, never the normative text.
 *
 * @param label  The label.
 * @return Runs of other characters replaced by "_", trimmed of "_", upper case.
 */

static char *normalized_identifier(const char *label)
{
	return sp_upper(sp_strip_chars(Re::sub_p("[^A-Za-z0-9]+", 0, "_", label, 0), "_"));
}

/**
 * @brief Tells whether a list of integers, sorted, has no gap.
 *
 * @param labels  List of int.
 * @return true when every sorted neighbour is one more than the one before.
 */

static bool contiguous(const sp_val *labels)
{
	size_t n, i;
	int64_t *values = sorted_ints(labels, &n);

	for (i = 1; i < n; i++) {
		if (values[i] - values[i - 1] != 1)
			return false;
	}

	return true;
}

/**
 * @brief Describes one unpositioned label, with the reason it has no position.
 *
 * A label whose range parses but names bits of a wider value is understood
 * and deferred. A label with no usable range at all is not understood.
 *
 * @param cell          Cell dict with "text" and "cell_id".
 * @param ruler_labels  List of int: the visible ruler labels.
 * @param word_width    Width of one word; STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH
 *                      by default.
 * @return The unresolved label; NULL with a pending error on failure.
 * @exception KeyError when the cell lacks "text" or "cell_id".
 */

StandardUnresolvedLabel *standard_semantic_unresolved_label_of(const sp_val *cell,
									 const sp_val *ruler_labels,
									 int64_t word_width)
{
	StandardUnresolvedLabel *label = StandardUnresolvedLabel::create();
	RangeContext *context = RangeContext::create();
	Vec *ranges;
	size_t i;

	if (!spv_has(cell, "text"))
		return static_cast<StandardUnresolvedLabel*>(sp_raise(&KeyError, "'text'"));

	if (!spv_has(cell, "cell_id"))
		return static_cast<StandardUnresolvedLabel*>(sp_raise(&KeyError, "'cell_id'"));

	context->in_bitfield_region = true;
	context->ruler_labels = spv_copy(ruler_labels);
	context->word_width = word_width ? word_width : STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH;
	label->label = sp_strip(text_of(spv_get(cell, "text")));
	label->cell_id = text_of(spv_get(cell, "cell_id"));
	ranges = standard_stated_range_parse_stated_ranges(label->label, context);

	if (!ranges)
		return NULL;

	for (i = 0; i < ranges->len; i++) {
		const ParsedBitRange *item = static_cast<const ParsedBitRange*>(ranges->items[i]);

		if (item->status == RANGE_STATUS_ACCEPTED &&
		    item->domain == RANGE_DOMAIN_EXCEEDS_WORD_WIDTH) {
			label->cause = UNRESOLVED_CAUSE_VALUE_LOCAL_DEFERRED;
			label->declared_msb = spv_int(item->high_bit);
			label->declared_lsb = spv_int(item->low_bit);
			break;
		}
	}

	return label;
}

/**
 * @brief Gives the record of a candidate that could not be promoted.
 *
 * @param candidate_id  The candidate.
 * @param reason        Machine-readable reason.
 * @param detail        What a reviewer reads.
 * @return {"candidate_id", "reason", "detail"}.
 */

static sp_val *blocked_record(const char *candidate_id, const char *reason, const char *detail)
{
	return spv_dict_of("candidate_id", spv_str(candidate_id), "reason", spv_str(reason),
			   "detail", spv_str(detail), NULL);
}

/**
 * @brief Gives the number of bits of a position.
 *
 * @return msb - lsb + 1.
 */

int64_t StandardSemanticPosition::width() const
{
	return this->msb - this->lsb + 1;
}

/**
 * @brief Gives the bits the label declares.
 *
 * @param msb   Receives the declared msb, or the physical one when none is declared.
 * @param lsb   Receives the declared lsb, or the physical one when none is declared.
 */

void StandardSemanticPosition::declared(int64_t *msb, int64_t *lsb) const
{
	*msb = this->declared_msb ? spv_as_int(this->declared_msb, 0) : this->msb;
	*lsb = this->declared_lsb ? spv_as_int(this->declared_lsb, 0) : this->lsb;
}

/**
 * @brief Creates a position.
 *
 * @param msb      Highest bit, in the word.
 * @param lsb      Lowest bit, in the word.
 * @param covered  List of int: the bits, ascending.
 * @param source   The authority that placed it.
 * @return The position, with no stated range, measurement or warning.
 */

static StandardSemanticPosition *position_new(int64_t msb, int64_t lsb, sp_val *covered,
						       enum position_source source)
{
	StandardSemanticPosition *self = SP_NEW(StandardSemanticPosition);

	self->msb = msb;
	self->lsb = lsb;
	self->covered = covered;
	self->source = source;
	self->warnings = Strv::create();

	return self;
}

/**
 * @brief Gives the position a contiguous run of covered ruler labels measures.
 *
 * A bit number measured against a piece of a ruler is a bit number in that
 * piece's numbering, so a ruler that is not a whole one is said out loud.
 *
 * @param covered     List of int: labels the span covers.
 * @param labels      List of int: the visible ruler labels.
 * @param word_width  Width of a word.
 * @return The position; NULL when the run is empty, broken or off the ruler.
 */

static StandardSemanticPosition *geometric_position(const sp_val *covered,
							     const sp_val *labels,
							     int64_t word_width)
{
	StandardSemanticPosition *position;
	size_t n;
	int64_t *values;
	sp_val *ascending = spv_list();
	size_t i;

	if (!spv_len(covered) || !contiguous(covered) || !ints_subset(covered, labels))
		return NULL;

	values = sorted_ints(covered, &n);

	for (i = 0; i < n; i++)
		spv_append(ascending, spv_int(values[i]));

	position = position_new(values[n - 1], values[0], ascending,
				POSITION_SOURCE_GEOMETRIC_RULER);
	position->geometry_msb = spv_int(values[n - 1]);
	position->geometry_lsb = spv_int(values[0]);

	if (!standard_stated_range_ruler_is_trusted(labels, word_width))
		position->warnings->push(STANDARD_SEMANTIC_PARTIAL_RULER_WARNING);

	return position;
}

/**
 * @brief Finds the stated range that states exactly a pair of bits.
 *
 * @param ranges  Vector of StandardStatedBitRange *.
 * @param msb     Highest bit wanted.
 * @param lsb     Lowest bit wanted.
 * @return The first such range, or NULL.
 */

static StandardStatedBitRange *range_stating(const Vec *ranges, int64_t msb,
						       int64_t lsb)
{
	size_t i;

	for (i = 0; i < ranges->len; i++) {
		StandardStatedBitRange *item = static_cast<StandardStatedBitRange*>(ranges->items[i]);

		if (item->high_bit == msb && item->low_bit == lsb)
			return item;
	}

	return NULL;
}

/**
 * @brief Finds where one span's bits are, preferring what the document says outright.
 *
 * A stated range and a measurement are never combined: if the label states a
 * range, that range is the answer and the measurement becomes an audit note.
 *
 * @param text            Cell text, the normative label.
 * @param cell_id         Identifier of the cell.
 * @param source_ids      Canonical sources the cell cites.
 * @param provenance      Provenance grade of the cell.
 * @param covered_labels  List of int: ruler labels the span covers.
 * @param ruler_labels    List of int: the visible ruler labels.
 * @param opts            Options; NULL for the defaults.
 * @param why             Receives the reason the position could not be
 *                        resolved, "" when it was.
 * @param blocking        Receives whether that reason should block the whole
 *                        candidate instead of leaving one field out.
 * @return The position; NULL when it could not be resolved. NULL is also the
 *         error sentinel: test sp_err().
 */

StandardSemanticPosition *
standard_semantic_resolve_position(const char *text, const char *cell_id,
				   const Strv *source_ids, const char *provenance,
				   const sp_val *covered_labels, const sp_val *ruler_labels,
				   const struct standard_semantic_resolve_position_opts *opts,
				   const char **why, bool *blocking)
{
	struct standard_semantic_resolve_position_opts defaults = { 0 };
	RangeContext *context = RangeContext::create();
	StandardSemanticPosition *position, *geometry;
	StandardStatedBitRange *stated;
	Vec *ranges, *usable;
	int64_t word_width;
	size_t i;

	if (!opts)
		opts = &defaults;

	word_width = opts->word_width ? opts->word_width : STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH;
	*why = "";
	*blocking = false;
	context->in_bitfield_region = true;
	context->ruler_labels = spv_copy(ruler_labels);
	context->word_width = word_width;
	ranges = standard_stated_range_stated_ranges_for_cell(text, cell_id, source_ids,
							      provenance, context, covered_labels);

	if (!ranges)
		return NULL;

	if (opts->packed) {
		const StandardPackedSlot *packed = opts->packed;

		/*
		 * The label states its own bits from zero; a rule of the document
		 * says which half of the word they are. Presenting that as a
		 * stated range would claim the diagram placed it.
		 */

		position = position_new(packed->msb, packed->lsb,
					int_range(packed->lsb, packed->msb + 1),
					POSITION_SOURCE_NORMATIVE_SUBFIELD_PROJECTION);
		position->stated = range_stating(ranges, packed->declared_msb, packed->declared_lsb);
		position->declared_msb = spv_int(packed->declared_msb);
		position->declared_lsb = spv_int(packed->declared_lsb);

		return position;
	}

	if (opts->segment && opts->segment->value_local()) {
		const StandardValueSegment *segment = opts->segment;

		/*
		 * A position in the value and in no word: the word holding it was
		 * proven elsewhere, and the word-local placement is this
		 * projection, never something the label said.
		 */

		position = position_new(word_width - 1, 0, int_range(0, word_width),
					POSITION_SOURCE_VALUE_LOCAL_PROJECTION);
		position->stated = range_stating(ranges, segment->declared_msb,
						 segment->declared_lsb);
		position->declared_msb = spv_int(segment->declared_msb);
		position->declared_lsb = spv_int(segment->declared_lsb);

		return position;
	}

	usable = Vec::create();

	for (i = 0; i < ranges->len; i++) {
		if ((static_cast<const StandardStatedBitRange*>(ranges->items[i]))->promotable())
			usable->push(ranges->items[i]);
	}

	if (usable->len > 1) {
		*why = "the label states more than one bit range";

		return NULL;
	}

	if (usable->len && opts->prose) {
		const StandardStatedBitRange *first = static_cast<const StandardStatedBitRange*>(usable->items[0]);

		/*
		 * The diagram and a rule both position this field, differently.
		 * Picking either one silently would hide a contradiction.
		 */

		if (opts->prose->high_bit != first->high_bit ||
		    opts->prose->low_bit != first->low_bit) {
			*why = sp_fmt("the label states bits %lld..%lld but a normative rule "
				      "states %lld..%lld",
				      (long long)first->high_bit, (long long)first->low_bit,
				      (long long)opts->prose->high_bit,
				      (long long)opts->prose->low_bit);
			*blocking = true;

			return NULL;
		}
	}

	if (usable->len) {
		stated = static_cast<StandardStatedBitRange*>(usable->items[0]);
		geometry = geometric_position(covered_labels, ruler_labels, word_width);
		position = position_new(stated->high_bit, stated->low_bit,
					int_range(stated->low_bit, stated->high_bit + 1),
					POSITION_SOURCE_STATED_RANGE);
		position->stated = stated;
		position->geometry_msb = geometry ? spv_int(geometry->msb) : NULL;
		position->geometry_lsb = geometry ? spv_int(geometry->lsb) : NULL;
		position->warnings = stated->warnings->copy();

		return position;
	}

	/* The diagram names this field and never positions it; a rule does. */

	if (opts->prose)
		return position_new(opts->prose->high_bit, opts->prose->low_bit,
				    int_range(opts->prose->low_bit, opts->prose->high_bit + 1),
				    POSITION_SOURCE_NORMATIVE_PROSE_RANGE);

	/*
	 * Only now does geometry matter, so only now do its gates apply.
	 * Corrupt geometry still blocks the whole candidate: it says the region
	 * was read wrongly.
	 */

	if (spv_len(covered_labels) && !contiguous(covered_labels)) {
		*why = "the span covers a broken label range";
		*blocking = true;

		return NULL;
	}

	if (spv_len(covered_labels) && !ints_subset(covered_labels, ruler_labels)) {
		*why = "the span covers labels the ruler does not have";
		*blocking = true;

		return NULL;
	}

	geometry = geometric_position(covered_labels, ruler_labels, word_width);

	if (geometry)
		return geometry;

	if (ranges->len) {
		const StandardStatedBitRange *first = static_cast<const StandardStatedBitRange*>(ranges->items[0]);
		const char *reason = first->warnings->len ? sp_join(", ", first->warnings)
							  : "the stated range is not usable";

		/* Something range-shaped was found and refused: say which reason. */

		*why = sp_fmt("stated range refused (%s)", reason);

		return NULL;
	}

	*why = "neither a stated range nor a usable ruler position";

	return NULL;
}

/**
 * @brief Gives the text form of a word key, the way the original orders words.
 *
 * @param word_index  Int, or NULL.
 * @param word_label  Label, or NULL.
 * @return "(<index or None>, <quoted label or None>)".
 */

static char *word_key(const sp_val *word_index, const char *word_label)
{
	return sp_fmt("(%s, %s)", word_index ? spv_to_str(word_index) : "None",
		      word_label ? sp_repr(word_label) : "None");
}

/**
 * @brief Gives the name a message uses for a word.
 *
 * @param word_index  Int, or NULL.
 * @param word_label  Label, or NULL.
 * @return The index when there is one, else the label, else "None".
 */

static const char *word_name(const sp_val *word_index, const char *word_label)
{
	if (word_index)
		return spv_to_str(word_index);

	return word_label ? word_label : "None";
}

/** @brief The fields and orphaned labels of one word. */

struct word_group {
	sp_val *word_index;
	const char *word_label;
	const char *key;        /**< word_key() of the pair. */
	Vec *fields;  /**< StandardFieldDefinition *. */
	sp_val *named;          /**< List of the orphaned cells of the word. */
};

/**
 * @brief Finds or creates the group of a word.
 *
 * @param groups      Word key to struct word_group *.
 * @param word_index  Int, or NULL.
 * @param word_label  Label, or NULL.
 * @return The group.
 */

static struct word_group *group_for(Map *groups, sp_val *word_index,
				    const char *word_label)
{
	char *key = word_key(word_index, word_label);
	struct word_group *group = static_cast<struct word_group*>(groups->get(key));

	if (!group) {
		group = SP_NEW(struct word_group);
		group->word_index = word_index;
		group->word_label = word_label;
		group->key = key;
		group->fields = Vec::create();
		group->named = spv_list();
		groups->set(key, group);
	}

	return group;
}

/**
 * @brief Orders word groups by the text form of their key.
 *
 * @param a    First group.
 * @param b    Second group.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison function.
 */

static int cmp_word_key(const void *a, const void *b, void *ctx)
{
	return strcmp(((const struct word_group *)a)->key, ((const struct word_group *)b)->key);
}

/**
 * @brief Orders word groups by the text form of their index, then of their key.
 *
 * Words with the same index (several unnumbered words) are told apart by
 * their label, so the order never depends on how a set happened to iterate.
 *
 * @param a    First group.
 * @param b    Second group.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison function.
 */

static int cmp_word_index(const void *a, const void *b, void *ctx)
{
	const struct word_group *x = static_cast<const struct word_group*>(a), *y = static_cast<const struct word_group*>(b);
	int c = strcmp(x->word_index ? spv_to_str(x->word_index) : "None",
		       y->word_index ? spv_to_str(y->word_index) : "None");

	return c ? c : strcmp(x->key, y->key);
}

/**
 * @brief Orders unresolved labels by their text.
 *
 * @param a    First label.
 * @param b    Second label.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison function.
 */

static int cmp_unresolved_label(const void *a, const void *b, void *ctx)
{
	return strcmp(((const StandardUnresolvedLabel *)a)->label,
		      ((const StandardUnresolvedLabel *)b)->label);
}

/**
 * @brief Gives the association of a cell, or the shared unresolved one.
 *
 * @param associations  Cell id to StandardWordAssociation *.
 * @param cell_id       Cell, or NULL.
 * @return The association.
 */

static const StandardWordAssociation *association_of(const Map *associations,
							       const char *cell_id)
{
	const StandardWordAssociation *found =
		static_cast<const StandardWordAssociation*>(cell_id ? associations->get(cell_id) : NULL);

	return found ? found : StandardWordAssociation::unresolved();
}

/**
 * @brief Sets the record of a refused candidate and returns no definition.
 *
 * @param blocked       Receives the record.
 * @param candidate_id  The candidate.
 * @param reason        Machine-readable reason.
 * @param detail        What a reviewer reads.
 * @return NULL.
 */

static StandardBitfieldDefinition *refuse(sp_val **blocked, const char *candidate_id,
						   const char *reason, const char *detail)
{
	*blocked = blocked_record(candidate_id, reason, detail);

	return NULL;
}

/**
 * @brief Builds a set of the keys of a map.
 *
 * @param map  Any map.
 * @return Its keys.
 */

static Set *key_set(const Map *map)
{
	return Set::from_strv(Map::keys(map));
}

/**
 * @brief Turns one reviewed candidate into a definition, or says why it cannot be.
 *
 * Refused without a human approval that approves, was recorded against this
 * geometry, classifies every diagram field candidate, reviews every normative
 * link on offer and still matches the evidence the reviewer was shown.
 * Refused too when provenance is unresolved, the bit order is ambiguous, a
 * field belongs to no resolvable word, or fields overlap within a word.
 *
 * @param candidate              Bitfield candidate to promote.
 * @param table                  Table the candidate was read from.
 * @param approval               The reviewer's decision; NULL when none is recorded.
 * @param standard_id            Identifier of the standard.
 * @param revision               Revision of the standard.
 * @param corpus_fingerprint     Fingerprint of the current corpus.
 * @param layout_fingerprint     Fingerprint of the current layout.
 * @param structure_fingerprint  Fingerprint of the current structures.
 * @param opts                   Options; NULL for the defaults.
 * @param blocked                Receives {"candidate_id", "reason", "detail"}
 *                               when the candidate is refused, NULL otherwise.
 * @return The definition; NULL when the candidate is refused, and then
 *         @p blocked says why. NULL with @p blocked left NULL is the error
 *         sentinel: test sp_err().
 */

StandardBitfieldDefinition *
standard_semantic_promote_bitfield(const StandardBitfieldCandidate *candidate,
				   const StandardTableCandidate *table,
				   const StandardBitfieldApproval *approval,
				   const char *standard_id, const char *revision,
				   const char *corpus_fingerprint, const char *layout_fingerprint,
				   const char *structure_fingerprint,
				   const struct standard_semantic_promote_bitfield_opts *opts,
				   sp_val **blocked)
{
	struct standard_semantic_promote_bitfield_opts defaults = { 0 };
	const char *id = candidate->bitfield_id;
	Map *available, *packed, *associations, *segments, *groups, *accepted, *links;
	Map *by_word, *by_orphan, *universe_map;
	Vec *pairs, *originals, *entries, *fields, *sorted_words, *universe;
	Vec *unresolved_words;
	Strv *roles, *warnings, *supporting, *unresolved, *keys;
	Set *value_cells, *field_cells;
	StandardBitfieldDefinition *definition;
	enum structural_completeness structural;
	enum bit_order order;
	sp_val *payload, *table_payload, *labels, *refusals = NULL, *orphaned, *orphans, *cell;
	sp_val *field_ids;
	int64_t word_width;
	size_t i, j;
	bool geometric_row = false;
	char *fingerprint;

	if (!opts)
		opts = &defaults;

	*blocked = NULL;
	word_width = opts->word_width ? opts->word_width : STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH;

	if (!approval)
		return refuse(blocked, id, "NO_HUMAN_REVIEW",
			      "no human approval recorded for this candidate");

	if (!approval->approves())
		return refuse(blocked, id, "HUMAN_REVIEW_REJECTED",
			      sp_fmt("human verdict is %s", approval->verdict));

	if (!sp_streq(approval->structure_fingerprint, structure_fingerprint))
		return refuse(blocked, id, "STALE_APPROVAL",
			      "approval was recorded against other geometry");

	if (standard_structure_unresolved_semantic_cells(table)->len)
		return refuse(blocked, id, "UNRESOLVED_PROVENANCE",
			      "the source table has semantic cells with no source");

	labels = spv_list();

	for (i = 0; i < candidate->bit_labels->len; i++)
		spv_append(labels, spv_int(((const StandardBitLabel *)
						    candidate->bit_labels->items[i])->value));

	order = standard_semantic_bit_order_of(labels);

	if (order == BIT_ORDER_UNKNOWN)
		return refuse(blocked, id, "AMBIGUOUS_BIT_ORDER",
			      "the ruler is not a single ascending or descending run");

	available = opts->prose_links ? opts->prose_links->copy() : Map::create();
	payload = candidate->to_val();
	table_payload = table->to_val();
	associations = StandardWordAssociation::associate_words(table_payload);

	if (!associations)
		return NULL;

	/*
	 * A role list classifies what the diagram shows, and only that. A label
	 * stating bits of a wider value becomes classifiable only once its other
	 * half is proved, so the pairing runs before the reviewer's role list is
	 * counted against the candidates.
	 */

	packed = opts->packed_slots ? opts->packed_slots->copy() : Map::create();
	pairs = StandardValuePair::value_local_pairs(payload, table_payload, word_width, &refusals);

	if (!pairs)
		return NULL;

	segments = Map::create();
	groups = Map::create();

	for (i = 0; i < pairs->len; i++) {
		StandardValuePair *pair = static_cast<StandardValuePair*>(pairs->items[i]);
		Map *by_cell = pair->by_cell();
		Strv *cell_ids = pair->cell_ids();
		const char *cell_id;
		void *segment;

		SP_MAP_FOREACH(by_cell, cell_id, segment)
			segments->set(cell_id, segment);

		for (j = 0; j < cell_ids->len; j++)
			groups->set(cell_ids->items[j], pair);
	}

	value_cells = key_set(segments);
	originals = StandardWordAssociation::field_candidates(payload, table_payload, opts->words,
								NULL, value_cells);

	if (!originals)
		return NULL;

	if (approval->span_roles->len != originals->len)
		return refuse(blocked, id, "SPANS_NOT_CLASSIFIED",
			      sp_fmt("the candidate has %zu diagram field candidates; "
				     "the approval classifies %zu",
				     originals->len, approval->span_roles->len));

	accepted = Map::create();
	keys = (Map::keys(available))->sorted();

	for (i = 0; i < keys->len; i++) {
		const char *cell_id = keys->items[i];
		const StandardNormativeRangeLink *link = static_cast<const StandardNormativeRangeLink*>(available->get(cell_id));
		StandardReviewedLink *decision =
			standard_bitfield_approval_reviewed(approval, cell_id);

		/* Silence is not consent. */

		if (!decision)
			return refuse(blocked, id, "PROSE_LINK_NOT_REVIEWED",
				      sp_fmt("normative link %s positions %s and the approval "
					     "does not review it",
					     link->link_fingerprint, sp_repr(link->target_label)));

		if (!decision->matches(link))
			return refuse(blocked, id, "STALE_PROSE_LINK",
				      sp_fmt("normative link for %s no longer matches the "
					     "evidence the reviewer accepted",
					     sp_repr(link->target_label)));

		if (decision->accepted)
			accepted->set(cell_id, decision);
	}

	for (i = 0; i < approval->reviewed_links->len; i++) {
		const StandardReviewedLink *decision = static_cast<const StandardReviewedLink*>(approval->reviewed_links->items[i]);

		if (!available->has(decision->target_cell_id))
			return refuse(blocked, id, "PROSE_LINK_MISSING",
				      sp_fmt("the approval reviews link %s, which this candidate "
					     "no longer offers",
					     decision->link_fingerprint));
	}

	if (approval->review_evidence_fingerprint) {
		char *current = standard_semantic_review_evidence_fingerprint(
			id, structure_fingerprint, table_payload, originals, approval->span_roles,
			associations, approval->reviewed_links, segments, packed);

		if (!current)
			return NULL;

		if (!sp_streq(current, approval->review_evidence_fingerprint))
			return refuse(blocked, id, "STALE_REVIEW_EVIDENCE",
				      "what the reviewer was shown is not what this candidate is "
				      "now");
	}

	links = Map::create();
	keys = Map::keys(accepted);

	for (i = 0; i < keys->len; i++)
		links->set(keys->items[i], available->get(keys->items[i]));

	entries = StandardWordAssociation::field_candidates(payload, table_payload, opts->words,
							      key_set(links), value_cells);

	if (!entries)
		return NULL;

	roles = approval->span_roles->copy();

	for (i = originals->len; i < entries->len; i++) {
		const FieldCandidate *entry = static_cast<const FieldCandidate*>(entries->items[i]);
		const StandardReviewedLink *decision =
			static_cast<const StandardReviewedLink*>(entry->cell_id ? accepted->get(entry->cell_id) : NULL);

		if (!decision)
			return static_cast<StandardBitfieldDefinition*>(sp_raise(&KeyError, "%s", sp_repr(sp_or(entry->cell_id, ""))));

		roles->push(decision->role);
	}

	fields = Vec::create();
	warnings = Strv::create();
	supporting = Strv::create();
	unresolved = Strv::create();

	for (i = 0; i < entries->len && i < roles->len; i++) {
		const FieldCandidate *entry = static_cast<const FieldCandidate*>(entries->items[i]);
		const StandardWordAssociation *association;
		struct standard_semantic_resolve_position_opts resolve = { 0 };
		StandardSemanticPosition *position;
		const StandardNormativeRangeLink *link;
		const StandardValueSegment *segment;
		const StandardValuePair *pair;
		const StandardPackedSlot *slot;
		StandardFieldDefinition *field;
		const StandardStatedBitRange *stated;
		enum semantic_role semantic;
		enum span_role role;
		const char *why, *label_text;
		int64_t index = entry->index, declared_msb, declared_lsb;
		bool blocking;
		sp_val *identity;
		Strv *field_warnings;

		if (!span_role_parse(roles->items[i], &role))
			return static_cast<StandardBitfieldDefinition*>(sp_raise(&ValueError, "%s is not a valid SpanRole",
					sp_repr(roles->items[i])));

		if (role == SPAN_ROLE_UNKNOWN)
			return refuse(blocked, id, "SPAN_UNCLASSIFIED",
				      sp_fmt("field candidate %lld is still UNKNOWN", (long long)index));

		if (role != SPAN_ROLE_FIELD && role != SPAN_ROLE_RESERVED)
			continue;

		if (sp_empty(entry->cell_id))
			return refuse(blocked, id, "SPAN_CELL_MISSING",
				      sp_fmt("field candidate %lld has no cell in the table",
					     (long long)index));

		if (sp_streq(entry->provenance, provenance_quality_str(PROVENANCE_QUALITY_UNRESOLVED)) ||
		    !entry->source_ids->len)
			return refuse(blocked, id, "UNRESOLVED_PROVENANCE",
				      sp_fmt("field candidate %lld has no canonical source",
					     (long long)index));

		association = association_of(associations, entry->cell_id);

		/*
		 * Several words share this band and its lines could not be told
		 * apart. Guessing which word owns the bits is exactly the mistake
		 * this stage exists to stop.
		 */

		if (!association->resolved())
			return refuse(blocked, id, "WORD_ASSOCIATION_UNRESOLVED",
				      sp_fmt("field candidate %lld belongs to no resolvable word (%s)",
					     (long long)index,
					     association->warnings->len
						     ? sp_join(", ", association->warnings)
						     : "no word evidence"));

		link = static_cast<const StandardNormativeRangeLink*>(links->get(entry->cell_id));
		segment = static_cast<const StandardValueSegment*>(segments->get(entry->cell_id));
		pair = static_cast<const StandardValuePair*>(groups->get(entry->cell_id));
		slot = static_cast<const StandardPackedSlot*>(packed->get(entry->cell_id));
		resolve.word_width = word_width;
		resolve.prose = link;
		resolve.segment = segment;
		resolve.packed = slot;
		position = standard_semantic_resolve_position(entry->text, entry->cell_id,
							      entry->source_ids, entry->provenance,
							      entry->covered_labels, labels, &resolve,
							      &why, &blocking);

		if (!position && sp_err())
			return NULL;

		if (blocking) {
			const char *reason = sp_contains(why, "normative rule")
						     ? "PROSE_RANGE_CONFLICTS_LOCAL"
					     : sp_contains(why, "broken") ? "SPAN_NOT_CONTIGUOUS"
									  : "SPAN_OUTSIDE_RULER";

			return refuse(blocked, id, reason,
				      sp_fmt("field candidate %lld %s", (long long)index, why));
		}

		/*
		 * A field a person named but whose bits nothing states and nothing
		 * measures. Leave it out rather than invent it, and say so.
		 */

		if (!position) {
			unresolved->push(sp_fmt("field candidate %lld: %s", (long long)index,
							why));
			continue;
		}

		semantic = role == SPAN_ROLE_RESERVED ? SEMANTIC_ROLE_RESERVED : SEMANTIC_ROLE_FIELD;
		stated = position->stated;

		/*
		 * A link enters the identity only of a field it positioned, and a
		 * projection or a packing only of a field they placed, so none of
		 * them renames a field that predates it.
		 */

		identity = spv_list_of(9, spv_str(id), spv_str(structure_fingerprint),
				       spv_str(entry->text), spv_copy(position->covered),
				       spv_from_strv(entry->source_ids),
				       spv_str(semantic_role_str(semantic)),
				       spv_str(position_source_str(position->source)),
				       association->word_index, str_or_none(association->word_label));

		if (position->source == POSITION_SOURCE_NORMATIVE_PROSE_RANGE)
			spv_append(identity, spv_str(link->link_fingerprint));

		if (slot)
			spv_append(identity,
				   spv_list_of(3, spv_str(slot->packing_group_id),
					       spv_str(packing_slot_str(slot->slot)),
					       spv_str(slot->source_id)));

		if (position->source == POSITION_SOURCE_VALUE_LOCAL_PROJECTION)
			spv_append(identity, spv_list_of(3, spv_str(pair->group_id),
							 spv_int(segment->declared_msb),
							 spv_int(segment->declared_lsb)));

		fingerprint = standard_schema_sha256_json(identity);

		if (!fingerprint)
			return NULL;

		position->declared(&declared_msb, &declared_lsb);
		label_text = stated ? stated->display_label : entry->text;
		field = StandardFieldDefinition::create();
		field->field_id = sp_cat("fld-", sp_slice(fingerprint, 0, 16), NULL);
		field->label = entry->text;
		field->display_label = label_text;
		field->normalized_identifier = normalized_identifier(label_text);
		field->semantic_role = semantic;
		field->word_index = association->word_index;
		field->msb = position->msb;
		field->lsb = position->lsb;
		field->width = position->width();
		field->covered_bit_labels = spv_copy(position->covered);
		field->source_cell_ids->push(entry->cell_id);
		field->supporting_source_ids = entry->source_ids->copy();
		field->provenance_grades->push(entry->provenance);
		field->word_label = association->word_label;
		field->word_association_source = association->association_source;

		if (position->source == POSITION_SOURCE_NORMATIVE_PROSE_RANGE) {
			field->normative_source_id = link->requirement_source_id;
			field->normative_link_fingerprint = link->link_fingerprint;
		} else if (slot) {
			field->normative_source_id = slot->source_id;
		}

		field->position_source = position->source;
		field->stated_range_text = stated ? stated->range_text : NULL;
		field->stated_range_syntax = stated ? Syntax::kind_str(stated->syntax_kind) : NULL;
		field->geometry_conflict = stated && stated->geometry_conflict;
		field->geometry_msb = position->geometry_msb;
		field->geometry_lsb = position->geometry_lsb;

		if (slot && slot->slot == PACKING_SLOT_HIGH_SLOT)
			field->coordinate_domain = COORDINATE_DOMAIN_VALUE_LOCAL;
		else if (segment)
			field->coordinate_domain = segment->coordinate_domain();
		else
			field->coordinate_domain = COORDINATE_DOMAIN_WORD_LOCAL;

		field->declared_msb = spv_int(declared_msb);
		field->declared_lsb = spv_int(declared_lsb);
		field->value_group_id = pair ? pair->group_id : NULL;

		if (pair)
			field->value_width = spv_int(pair->value_width);
		else if (slot)
			field->value_width = spv_int(slot->value_width);

		field->segment_index = segment ? spv_int(segment->segment_index) : NULL;
		field->segment_count = pair ? spv_int(pair->segment_count()) : NULL;

		if (position->source == POSITION_SOURCE_VALUE_LOCAL_PROJECTION)
			field->projection_source = pair->projection_source;
		else if (slot)
			field->projection_source = slot->authority;

		field->packing_group_id = slot ? slot->packing_group_id : NULL;
		field->packing_slot = slot ? packing_slot_str(slot->slot) : NULL;
		field->projection_reference = slot ? slot->cross_reference : NULL;
		field_warnings = entry->warnings->copy();
		field_warnings->extend(position->warnings);
		field->warnings = dedupe(field_warnings);
		fields->push(field);
		supporting->extend(entry->source_ids);
	}

	if (!fields->len)
		return refuse(blocked, id,
			      unresolved->len ? "NO_RESOLVED_FIELD_POSITION" : "NO_PROMOTABLE_SPAN",
			      unresolved->len ? unresolved->items[0]
					      : "no candidate was classified as a field");

	warnings->extend(unresolved);

	/* Bits are local to their word, so only fields sharing a word can collide. */

	by_word = Map::create();

	for (i = 0; i < fields->len; i++) {
		StandardFieldDefinition *field = static_cast<StandardFieldDefinition*>(fields->items[i]);

		group_for(by_word, field->word_index, field->word_label)->fields->push(field);
	}

	sorted_words = Map::values(by_word);
	sorted_words->sort(cmp_word_key, NULL);

	for (i = 0; i < sorted_words->len; i++) {
		const struct word_group *word = static_cast<const struct word_group*>(sorted_words->items[i]);
		Set *occupied = Set::create();

		for (j = 0; j < word->fields->len; j++) {
			const StandardFieldDefinition *field = static_cast<const StandardFieldDefinition*>(word->fields->items[j]);

			if (meets_bits(occupied, field->lsb, field->msb))
				return refuse(blocked, id, "OVERLAPPING_FIELDS",
					      sp_fmt("fields overlap in word %s",
						     word_name(word->word_index, word->word_label)));

			add_bits(occupied, field->lsb, field->msb);
		}

		/* Gaps are the document's, and are left exactly as they are. */

		if ((int64_t)Set::len(occupied) <
		    int_extreme(labels, true) - int_extreme(labels, false) + 1)
			warnings->push(
				     sp_fmt("word %s does not cover every ruler position",
					    word_name(word->word_index, word->word_label)));
	}

	/*
	 * A gap is only a gap when nothing in the diagram claims those bits.
	 * Where the word still has room and the diagram shows a name nobody
	 * positioned, the definition is not describing that word. Every word the
	 * diagram shows something in is looked at, not only the words that
	 * yielded a field.
	 */

	structural = STRUCTURAL_COMPLETENESS_STRUCTURALLY_COMPLETE;
	orphans = StandardWordAssociation::unpositioned_labels(payload, table_payload,
								 opts->words);

	if (!orphans)
		return NULL;

	field_cells = Set::create();

	for (i = 0; i < fields->len; i++)
		Set::add(field_cells, ((const StandardFieldDefinition *)fields->items[i])
						->source_cell_ids->items[0]);

	orphaned = spv_list();

	SPV_LIST_FOREACH(orphans, cell) {
		if (!Set::has(field_cells, text_of(spv_get(cell, "cell_id"))))
			spv_append(orphaned, cell);
	}

	by_orphan = Map::create();

	SPV_LIST_FOREACH(orphaned, cell) {
		const StandardWordAssociation *association =
			association_of(associations, text_of(spv_get(cell, "cell_id")));

		spv_append(group_for(by_orphan, association->word_index,
				     association->word_label)->named,
			   cell);
	}

	universe_map = Map::create();

	{
		const char *key;
		void *value;

		SP_MAP_FOREACH(by_word, key, value) {
			const struct word_group *word = static_cast<const struct word_group*>(value);
			struct word_group *merged = group_for(universe_map, word->word_index,
							      word->word_label);

			merged->fields->extend(word->fields);
		}

		SP_MAP_FOREACH(by_orphan, key, value) {
			const struct word_group *word = static_cast<const struct word_group*>(value);
			struct word_group *merged = group_for(universe_map, word->word_index,
							      word->word_label);

			spv_extend(merged->named, word->named);
		}

		(void)key;
	}

	universe = Map::values(universe_map);
	universe->sort(cmp_word_index, NULL);
	unresolved_words = Vec::create();

	for (i = 0; i < universe->len; i++) {
		const struct word_group *word = static_cast<const struct word_group*>(universe->items[i]);
		Set *occupied = Set::create(), *sources = Set::create();
		StandardUnresolvedWord *record;
		Vec *classified = Vec::create();
		Strv *texts = Strv::create();
		const char *name;
		size_t named = spv_len(word->named), deferred = 0;
		int64_t unclaimed;

		for (j = 0; j < word->fields->len; j++) {
			const StandardFieldDefinition *field = static_cast<const StandardFieldDefinition*>(word->fields->items[j]);

			add_bits(occupied, field->lsb, field->msb);
		}

		if ((int64_t)Set::len(occupied) >= word_width || !named)
			continue;

		structural = STRUCTURAL_COMPLETENESS_STRUCTURALLY_INCOMPLETE;
		name = word_name(word->word_index, word->word_label);

		SPV_LIST_FOREACH(word->named, cell) {
			StandardUnresolvedLabel *item =
				standard_semantic_unresolved_label_of(cell, labels, word_width);

			if (!item)
				return NULL;

			classified->push(item);
		}

		classified->sort(cmp_unresolved_label, NULL);

		for (j = 0; j < classified->len; j++) {
			const StandardUnresolvedLabel *item = static_cast<const StandardUnresolvedLabel*>(classified->items[j]);

			if (item->cause == UNRESOLVED_CAUSE_VALUE_LOCAL_DEFERRED)
				deferred++;
		}

		unclaimed = word_width - (int64_t)Set::len(occupied);

		/*
		 * The sentence for a word of plain unpositioned labels stays as
		 * it was; a deferred value-local label earns its own clause.
		 */

		if (deferred != named || !deferred)
			warnings->push(sp_fmt("word %s has %lld unclaimed bit(s) and %zu "
						      "label(s) the diagram never positions",
						      name, (long long)unclaimed, named - deferred));
		else
			warnings->push(sp_fmt("word %s has %lld unclaimed bit(s) and %zu "
						      "value-local label(s) not yet projected",
						      name, (long long)unclaimed, deferred));

		if (deferred && deferred != named)
			warnings->push(sp_fmt("word %s also has %zu value-local label(s) "
						      "not yet projected",
						      name, deferred));

		SPV_LIST_FOREACH(word->named, cell) {
			sp_val *value;

			texts->push(sp_strip(text_of(spv_get(cell, "text"))));

			SPV_LIST_FOREACH(spv_get(cell, "source_ids"), value)
				Set::add(sources, text_of(value));
		}

		record = StandardUnresolvedWord::create();
		record->word_index = word->word_index;
		record->word_label = word->word_label;
		record->unpositioned_labels = texts->sorted();
		record->supporting_source_ids = sources->sorted();
		record->field_count = (int64_t)word->fields->len;
		record->unresolved_labels = classified;
		unresolved_words->push(record);
	}

	if (!standard_stated_range_ruler_is_trusted(labels, word_width))
		warnings->push(STANDARD_SEMANTIC_RULER_FRAGMENTED);

	for (i = 0; i < fields->len; i++) {
		const StandardFieldDefinition *field = static_cast<const StandardFieldDefinition*>(fields->items[i]);

		if (field->word_association_source == ASSOCIATION_SOURCE_GEOMETRIC_ROW)
			geometric_row = true;
	}

	/*
	 * A claim about several words resting on horizontal bands is the very
	 * thing that produced false overlaps before.
	 */

	if (geometric_row && Map::get_len(by_word) > 1) {
		warnings->push("word identity for a multi-word definition rests on geometry");
		unresolved->push("multi-word grouping is geometric, not stated");
	}

	field_ids = spv_list();

	for (i = 0; i < fields->len; i++)
		spv_append(field_ids, spv_str(((const StandardFieldDefinition *)
						       fields->items[i])->field_id));

	fingerprint = standard_schema_sha256_json(spv_list_of(
		5, spv_str(id), spv_str(corpus_fingerprint), spv_str(layout_fingerprint),
		spv_str(structure_fingerprint), field_ids));

	if (!fingerprint)
		return NULL;

	definition = StandardBitfieldDefinition::create();
	definition->schema_version = STANDARD_SEMANTIC_SEMANTIC_SCHEMA_VERSION;
	definition->definition_id = sp_cat("bfd-", sp_slice(fingerprint, 0, 16), NULL);
	definition->standard_id = standard_id;
	definition->revision = revision;
	definition->corpus_fingerprint = corpus_fingerprint;
	definition->layout_fingerprint = layout_fingerprint;
	definition->structure_fingerprint = structure_fingerprint;
	definition->semantic_model_version = STANDARD_SEMANTIC_SEMANTIC_MODEL_VERSION;
	definition->source_bitfield_candidate_id = id;
	definition->source_table_id = candidate->table_id;
	definition->pages = table->page_start == table->page_end
				    ? spv_list_of(1, spv_int(table->page_start))
				    : int_range(table->page_start, table->page_end + 1);
	definition->bit_order = order;
	definition->visible_bit_labels = labels;
	definition->fields = fields;
	definition->supporting_source_ids = dedupe(supporting);
	definition->approved_by = approval->reviewer;
	definition->approved_at = approval->reviewed_at;
	definition->approval_verdict = approval->verdict;
	definition->provenance_status = "COMPLETE";
	definition->completeness = unresolved->len ? DEFINITION_COMPLETENESS_PARTIAL
						   : DEFINITION_COMPLETENESS_COMPLETE;
	definition->structural_completeness = structural;
	definition->unresolved_words = unresolved_words;
	definition->unresolved_field_count = (int64_t)unresolved->len;
	definition->warnings = warnings;
	fingerprint = standard_schema_sha256_json(definition->to_val());

	if (!fingerprint)
		return NULL;

	definition->semantic_fingerprint = fingerprint;

	return definition;
}

/**
 * @brief Reads a required key of a table payload.
 *
 * @param d    Dict to read.
 * @param key  Key wanted.
 * @return The value; NULL with KeyError pending when it is absent.
 */

static sp_val *required(const sp_val *d, const char *key)
{
	if (!spv_has(d, key))
		return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(key)));

	return spv_get(d, key);
}

/**
 * @brief Gives the canonical text of every cell of a table payload.
 *
 * @param table  Table payload with its "rows" and their "cells".
 * @return Dict of cell id to text; NULL with KeyError pending when a row or a
 *         cell lacks a required key.
 */

static sp_val *canonical_texts(const sp_val *table)
{
	sp_val *canonical = spv_dict(), *rows, *row, *cells, *cell, *cell_id, *text;

	rows = required(table, "rows");

	if (!rows)
		return NULL;

	SPV_LIST_FOREACH(rows, row) {
		cells = required(row, "cells");

		if (!cells)
			return NULL;

		SPV_LIST_FOREACH(cells, cell) {
			cell_id = required(cell, "cell_id");

			if (!cell_id)
				return NULL;

			text = required(cell, "text");

			if (!text)
				return NULL;

			spv_set(canonical, text_of(cell_id), spv_str(text_of(text)));
		}
	}

	return canonical;
}

/**
 * @brief Orders reviewed links by their fingerprint.
 *
 * @param a    First link.
 * @param b    Second link.
 * @param ctx  Unused.
 * @return Negative, zero or positive, as a comparison function.
 */

static int cmp_link_fingerprint(const void *a, const void *b, void *ctx)
{
	return strcmp(((const StandardReviewedLink *)a)->link_fingerprint,
		      ((const StandardReviewedLink *)b)->link_fingerprint);
}

/**
 * @brief Gives exactly what a reviewer decided, in one canonical form.
 *
 * It binds the candidate and the geometry it was read from, the field
 * candidates in the order they were shown, the canonical text of the cell
 * each one is, the role given to each, the word each was assigned, and for
 * every normative link the decision plus the facts it rested on.
 *
 * The text is the cell's canonical text from the geometry store, never a
 * label derived from it: a derived label is presentation, and binding it
 * would expire every approval the moment the derivation improved. Provenance
 * grades, warnings, recommendations and rendering are outside it for the same
 * reason.
 *
 * A candidate whose bits were projected from value coordinates, or placed in
 * a packed word by a rule, also binds that projection; the key is written
 * only where such a projection exists.
 *
 * @param candidate_id           Identifier of the bitfield candidate.
 * @param structure_fingerprint  Fingerprint of the structures it was read from.
 * @param table                  Table payload (dict) with its "rows" and their "cells".
 * @param originals              Vector of FieldCandidate *, in the
 *                               order they were shown.
 * @param roles                  Role given to each of @p originals.
 * @param associations           Cell id to StandardWordAssociation *.
 * @param reviewed_links         Vector of StandardReviewedLink *.
 * @param value_segments         Cell id to StandardValueSegment *;
 *                               NULL reads as empty.
 * @param packed_slots           Cell id to StandardPackedSlot *; NULL
 *                               reads as empty.
 * @return A dict with "model", "approval_schema", "candidate", "structure",
 *         "candidates" and "links"; NULL with a pending error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

sp_val *standard_semantic_review_evidence(const char *candidate_id,
					  const char *structure_fingerprint, const sp_val *table,
					  const Vec *originals,
					  const Strv *roles,
					  const Map *associations,
					  const Vec *reviewed_links,
					  const Map *value_segments,
					  const Map *packed_slots)
{
	sp_val *canonical = canonical_texts(table), *candidates = spv_list(), *links = spv_list();
	Vec *sorted_links;
	size_t i;

	if (!canonical)
		return NULL;

	for (i = 0; i < originals->len && i < roles->len; i++) {
		const FieldCandidate *entry = static_cast<const FieldCandidate*>(originals->items[i]);
		const StandardWordAssociation *association =
			association_of(associations, entry->cell_id);
		const StandardValueSegment *segment =
			static_cast<const StandardValueSegment*>(entry->cell_id && value_segments ? value_segments->get(entry->cell_id)
							 : NULL);
		const StandardPackedSlot *slot =
			static_cast<const StandardPackedSlot*>(entry->cell_id && packed_slots ? packed_slots->get(entry->cell_id)
						       : NULL);
		sp_val *text = entry->cell_id ? spv_get(canonical, entry->cell_id) : NULL;
		sp_val *item;

		item = spv_dict_of("cell", str_or_none(entry->cell_id),
				   "text", text ? text : str_or_none(entry->text),
				   "role", spv_str(roles->items[i]),
				   "word", spv_list_of(2, association->word_index,
						       str_or_none(association->word_label)),
				   NULL);

		if (segment)
			spv_set(item, "value",
				spv_list_of(4, spv_int(segment->declared_msb),
					    spv_int(segment->declared_lsb),
					    spv_int(segment->segment_index), str_or_none(segment->base)));

		/*
		 * A reviewer accepting this accepted a placement the diagram never
		 * made, so the rule that made it is part of what was decided.
		 */

		if (slot)
			spv_set(item, "packed",
				spv_list_of(9, spv_int(slot->declared_msb), spv_int(slot->declared_lsb),
					    spv_int(slot->msb), spv_int(slot->lsb),
					    spv_str(packing_slot_str(slot->slot)),
					    str_or_none(slot->packing_group_id),
					    str_or_none(slot->authority), str_or_none(slot->source_id),
					    str_or_none(slot->cross_reference)));

		spv_append(candidates, item);
	}

	sorted_links = reviewed_links ? reviewed_links->copy() : Vec::create();
	sorted_links->sort(cmp_link_fingerprint, NULL);

	for (i = 0; i < sorted_links->len; i++) {
		const StandardReviewedLink *link = static_cast<const StandardReviewedLink*>(sorted_links->items[i]);
		sp_val *bound = spv_copy(link->bound());

		spv_append(bound, spv_bool(link->accepted));
		spv_append(bound, str_or_none(link->role));
		spv_append(links, bound);
	}

	return spv_dict_of("model", spv_str(STANDARD_SEMANTIC_SEMANTIC_MODEL_VERSION),
			   "approval_schema", spv_int(STANDARD_SEMANTIC_APPROVAL_SCHEMA_VERSION),
			   "candidate", spv_str(candidate_id),
			   "structure", spv_str(structure_fingerprint),
			   "candidates", candidates, "links", links, NULL);
}

/**
 * @brief Gives the hash of the one canonical evidence payload.
 *
 * Takes the arguments of standard_semantic_review_evidence().
 *
 * @param candidate_id           Identifier of the bitfield candidate.
 * @param structure_fingerprint  Fingerprint of the structures it was read from.
 * @param table                  Table payload (dict).
 * @param originals              Vector of FieldCandidate *.
 * @param roles                  Role given to each of @p originals.
 * @param associations           Cell id to StandardWordAssociation *.
 * @param reviewed_links         Vector of StandardReviewedLink *.
 * @param value_segments         Cell id to StandardValueSegment *, or NULL.
 * @param packed_slots           Cell id to StandardPackedSlot *, or NULL.
 * @return SHA-256, in hex, of the canonical JSON of the evidence; NULL with a
 *         pending error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

char *standard_semantic_review_evidence_fingerprint(const char *candidate_id,
						    const char *structure_fingerprint,
						    const sp_val *table,
						    const Vec *originals,
						    const Strv *roles,
						    const Map *associations,
						    const Vec *reviewed_links,
						    const Map *value_segments,
						    const Map *packed_slots)
{
	sp_val *evidence = standard_semantic_review_evidence(
		candidate_id, structure_fingerprint, table, originals, roles, associations,
		reviewed_links, value_segments, packed_slots);

	return evidence ? standard_schema_sha256_json(evidence) : NULL;
}

/**
 * @brief Gives every source id the cells of a table payload cite.
 *
 * @param table  Table payload with its "rows" and their "cells".
 * @return The cited source ids, without repeats; NULL with KeyError pending
 *         when a row or a cell lacks a required key.
 */

static Set *cited_sources(const sp_val *table)
{
	Set *cited = Set::create();
	sp_val *rows, *row, *cells, *cell, *value;

	rows = required(table, "rows");

	if (!rows)
		return NULL;

	SPV_LIST_FOREACH(rows, row) {
		cells = required(row, "cells");

		if (!cells)
			return NULL;

		SPV_LIST_FOREACH(cells, cell) {
			SPV_LIST_FOREACH(spv_get(cell, "source_ids"), value)
				Set::add(cited, text_of(value));
		}
	}

	return cited;
}

/**
 * @brief Gives the sections of the cited units, without repeats.
 *
 * @param cited  Source ids the diagram cites.
 * @param units  Vector of StandardDocumentUnit *.
 * @return The non-empty sections of the cited units that are known.
 */

static Set *cited_sections(const Set *cited, const Vec *units)
{
	Map *by_id = Map::create();
	Set *sections = Set::create();
	Strv *values = Set::items(cited);
	size_t i;

	for (i = 0; i < units->len; i++) {
		const StandardDocumentUnit *unit = static_cast<const StandardDocumentUnit*>(units->items[i]);

		by_id->set(sp_or(unit->source_id, ""), (void *)unit);
	}

	for (i = 0; i < values->len; i++) {
		const StandardDocumentUnit *unit = static_cast<const StandardDocumentUnit*>(by_id->get(values->items[i]));

		if (unit && !sp_empty(unit->section))
			Set::add(sections, unit->section);
	}

	return sections;
}

/**
 * @brief Finds where a word's two packed 16-bit quantities sit, when a rule says so.
 *
 * The sections consulted are the ones the diagram's own cells cite, and only
 * those. Where more than one applies they must agree: a disagreement is the
 * document contradicting itself and yields nothing.
 *
 * Promotion, approval counting and serving all ask here, in the serialized
 * form: a caller holding the structure objects passes what they serialize to.
 *
 * @param candidate   Bitfield candidate payload (dict).
 * @param table       Table payload (dict) with its "rows" and their "cells".
 * @param units       Vector of StandardDocumentUnit *; NULL or empty
 *                    yields nothing.
 * @param word_width  Width of one word; STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH
 *                    by default.
 * @return Map of cell id to StandardPackedSlot *, possibly empty;
 *         NULL with a pending error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

Map *standard_semantic_packed_slots_for(const sp_val *candidate, const sp_val *table,
						  const Vec *units,
						  int64_t word_width)
{
	Map *associated, *found = Map::create();
	Set *cited;
	Strv *sections;
	sp_val *associations = spv_dict();
	const char *cell_id;
	void *value;
	size_t i;

	if (!units || !units->len)
		return found;

	if (!word_width)
		word_width = STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH;

	associated = StandardWordAssociation::associate_words(table);

	if (!associated)
		return NULL;

	SP_MAP_FOREACH(associated, cell_id, value)
		spv_set(associations, cell_id,
			((const StandardWordAssociation *)value)->word_index);

	cited = cited_sources(table);

	if (!cited)
		return NULL;

	sections = cited_sections(cited, units)->sorted();

	for (i = 0; i < sections->len; i++) {
		sp_val *refusals = NULL;
		Map *projected = StandardSubfieldAssignment::packed_slot_projection(
			candidate, table, units, associations, sections->items[i], word_width,
			&refusals);

		if (!projected)
			return NULL;

		SP_MAP_FOREACH(projected, cell_id, value) {
			const StandardPackedSlot *slot = static_cast<const StandardPackedSlot*>(value);
			const StandardPackedSlot *previous = static_cast<const StandardPackedSlot*>(found->get(cell_id));

			/* Two applicable sections place the same quantity differently. */

			if (previous && (previous->msb != slot->msb || previous->lsb != slot->lsb))
				return Map::create();

			if (!previous)
				found->set(cell_id, value);
		}
	}

	return found;
}

/**
 * @brief Adds an integer to a sorted array of distinct integers.
 *
 * @param values  Array with room for one more.
 * @param n       Number of integers held; incremented when one is added.
 * @param value   Integer to add.
 */

static void insert_distinct(int64_t *values, size_t *n, int64_t value)
{
	size_t i, j;

	for (i = 0; i < *n && values[i] < value; i++)
		;

	if (i < *n && values[i] == value)
		return;

	for (j = *n; j > i; j--)
		values[j] = values[j - 1];

	values[i] = value;
	(*n)++;
}

/**
 * @brief Finds the rules that position a field this diagram names but never places.
 *
 * A label a proven word pair already positions is not offered as a target,
 * and only the sections the diagram itself cites are consulted.
 *
 * @param candidate   Bitfield candidate.
 * @param table       Table the candidate was read from.
 * @param units       Vector of StandardDocumentUnit *; NULL or empty
 *                    yields nothing.
 * @param layout      Layout artifact (dict) the page's words are read from;
 *                    NULL when there is none.
 * @param word_width  Width of one word; STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH
 *                    by default.
 * @return Map of target cell id to StandardNormativeRangeLink *,
 *         possibly empty; NULL with a pending error on failure.
 */

Map *
standard_semantic_normative_links_for(const StandardBitfieldCandidate *candidate,
				      const StandardTableCandidate *table,
				      const Vec *units, const sp_val *layout,
				      int64_t word_width)
{
	Map *found = Map::create(), *associations;
	Vec *pairs, *targets, *linked, *refused = NULL;
	Set *paired, *cited;
	sp_val *payload, *table_payload, *words, *refusals = NULL, *orphans, *cell;
	sp_val *diagram_words;
	int64_t *numbers;
	size_t count = 0, i, j;
	const char *cell_id;
	void *value;

	if (!units || !units->len)
		return found;

	if (!word_width)
		word_width = STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH;

	payload = candidate->to_val();
	table_payload = table->to_val();
	words = StandardWordAssociation::page_words(layout, candidate->page);

	/*
	 * A label a proven word pair already positions is not waiting for a
	 * rule to position it: a rule and a projection must not claim the same
	 * cell.
	 */

	pairs = StandardValuePair::value_local_pairs(payload, table_payload, word_width, &refusals);

	if (!pairs)
		return NULL;

	paired = Set::create();

	for (i = 0; i < pairs->len; i++) {
		Strv *cell_ids = (static_cast<const StandardValuePair*>(pairs->items[i]))->cell_ids();

		for (j = 0; j < cell_ids->len; j++)
			Set::add(paired, cell_ids->items[j]);
	}

	orphans = StandardWordAssociation::unpositioned_labels(payload, table_payload, words);

	if (!orphans)
		return NULL;

	targets = Vec::create();
	associations = NULL;

	SPV_LIST_FOREACH(orphans, cell) {
		ProseFieldTarget *target;
		sp_val *source;

		if (Set::has(paired, text_of(spv_get(cell, "cell_id"))))
			continue;

		if (!associations) {
			associations = StandardWordAssociation::associate_words(table_payload);

			if (!associations)
				return NULL;
		}

		if (!spv_has(cell, "provenance"))
			return static_cast<Map*>(sp_raise(&KeyError, "'provenance'"));

		target = ProseFieldTarget::create();
		target->cell_id = text_of(spv_get(cell, "cell_id"));
		target->label = sp_strip(text_of(spv_get(cell, "text")));
		target->word_index = association_of(associations, target->cell_id)->word_index;
		target->source_ids = Strv::create();

		SPV_LIST_FOREACH(spv_get(cell, "source_ids"), source)
			target->source_ids->push(text_of(source));

		target->provenance = text_of(spv_get(cell, "provenance"));
		targets->push(target);
	}

	if (!targets->len)
		return found;

	/*
	 * The sections the diagram itself cites: a rule from elsewhere is not
	 * talking about this structure just because it uses the same word.
	 */

	cited = cited_sources(table_payload);

	if (!cited)
		return NULL;

	numbers = static_cast<int64_t*>(sp_alloc_atomic(sizeof(int64_t) * (targets->len + Map::get_len(associations) + 1)));

	for (i = 0; i < targets->len; i++) {
		const ProseFieldTarget *target = static_cast<const ProseFieldTarget*>(targets->items[i]);

		if (target->word_index)
			insert_distinct(numbers, &count, spv_as_int(target->word_index, 0));
	}

	SP_MAP_FOREACH(associations, cell_id, value) {
		const StandardWordAssociation *association = static_cast<const StandardWordAssociation*>(value);

		if (association->word_index)
			insert_distinct(numbers, &count, spv_as_int(association->word_index, 0));
	}

	(void)cell_id;
	diagram_words = spv_list();

	for (i = 0; i < count; i++)
		spv_append(diagram_words, spv_int(numbers[i]));

	linked = standard_prose_range_normative_range_links(targets, units, candidate->bitfield_id,
							    cited_sections(cited, units),
							    diagram_words, word_width, &refused);

	if (!linked)
		return NULL;

	for (i = 0; i < linked->len; i++) {
		StandardNormativeRangeLink *item = static_cast<StandardNormativeRangeLink*>(linked->items[i]);

		found->set(item->target_cell_id, item);
	}

	return found;
}

/**
 * @brief Promotes every candidate a person approved, and records why the rest were not.
 *
 * Definitions whose approval states a packet identity are then grouped into
 * packets, by identity.
 *
 * @param structures             Structure set holding the tables and the candidates.
 * @param approvals              Candidate id to StandardBitfieldApproval *.
 * @param standard_id            Identifier of the standard.
 * @param revision               Revision of the standard.
 * @param corpus_fingerprint     Fingerprint of the current corpus.
 * @param layout_fingerprint     Fingerprint of the current layout.
 * @param structure_fingerprint  Fingerprint of the current structures.
 * @param layout                 Layout artifact (dict); NULL when there is none.
 * @param units                  Vector of StandardDocumentUnit *;
 *                               NULL reads as empty.
 * @return The semantic set; NULL with a pending error on failure.
 */

StandardSemanticSet *
standard_semantic_build_semantics(const StandardStructureSet *structures,
				  const Map *approvals, const char *standard_id,
				  const char *revision, const char *corpus_fingerprint,
				  const char *layout_fingerprint, const char *structure_fingerprint,
				  const sp_val *layout, const Vec *units)
{
	StandardSemanticSet *set = StandardSemanticSet::create();
	Map *tables = Map::create(), *grouped = Map::create();
	Strv *identities;
	size_t i, j, k;

	for (i = 0; i < structures->tables->len; i++) {
		StandardTableCandidate *table = static_cast<StandardTableCandidate*>(structures->tables->items[i]);

		tables->set(table->table_id, table);
	}

	for (i = 0; i < structures->bitfields->len; i++) {
		const StandardBitfieldCandidate *candidate = static_cast<const StandardBitfieldCandidate*>(structures->bitfields->items[i]);
		const StandardTableCandidate *table = static_cast<const StandardTableCandidate*>(tables->get(candidate->table_id));
		struct standard_semantic_promote_bitfield_opts opts = { 0 };
		StandardBitfieldDefinition *definition;
		Map *prose_links, *packed_slots;
		sp_val *reason = NULL;

		if (!table) {
			spv_append(set->blocked,
				   blocked_record(candidate->bitfield_id, "SOURCE_TABLE_MISSING",
						  "the candidate names a table that is not present"));
			continue;
		}

		prose_links = standard_semantic_normative_links_for(candidate, table, units, layout, 0);

		if (!prose_links)
			return NULL;

		packed_slots = standard_semantic_packed_slots_for(
			candidate->to_val(),
			table->to_val(), units, 0);

		if (!packed_slots)
			return NULL;

		opts.words = StandardWordAssociation::page_words(layout, candidate->page);
		opts.prose_links = prose_links;
		opts.packed_slots = packed_slots;
		definition = standard_semantic_promote_bitfield(
			candidate, table, static_cast<const StandardBitfieldApproval*>(approvals->get(candidate->bitfield_id)), standard_id,
			revision, corpus_fingerprint, layout_fingerprint, structure_fingerprint, &opts,
			&reason);

		if (definition)
			set->bitfields->push(definition);
		else if (reason)
			spv_append(set->blocked, reason);
		else
			return NULL;
	}

	for (i = 0; i < set->bitfields->len; i++) {
		StandardBitfieldDefinition *definition = static_cast<StandardBitfieldDefinition*>(set->bitfields->items[i]);
		const StandardBitfieldApproval *approval =
			static_cast<const StandardBitfieldApproval*>(approvals->get(definition->source_bitfield_candidate_id));

		if (!sp_empty(approval->packet_identity)) {
			Vec *members = static_cast<Vec*>(grouped->get(approval->packet_identity));

			if (!members) {
				members = Vec::create();
				grouped->set(approval->packet_identity, members);
			}

			members->push(definition);
		}
	}

	identities = (Map::keys(grouped))->sorted();

	for (i = 0; i < identities->len; i++) {
		const char *identity = identities->items[i];
		Vec *members = static_cast<Vec*>(grouped->get(identity));
		const StandardBitfieldDefinition *first = static_cast<const StandardBitfieldDefinition*>(members->items[0]);
		const StandardBitfieldApproval *approval =
			static_cast<const StandardBitfieldApproval*>(approvals->get(first->source_bitfield_candidate_id));
		StandardPacketDefinition *packet = StandardPacketDefinition::create();
		Strv *supporting = Strv::create();
		sp_val *ids = spv_list();
		char *fingerprint;

		for (j = 0; j < members->len; j++) {
			const StandardBitfieldDefinition *member = static_cast<const StandardBitfieldDefinition*>(members->items[j]);

			spv_append(ids, spv_str(member->definition_id));
			packet->bitfield_definition_ids->push(member->definition_id);

			for (k = 0; k < member->supporting_source_ids->len; k++)
				supporting->push(member->supporting_source_ids->items[k]);
		}

		fingerprint = standard_schema_sha256_json(spv_list_of(
			5, spv_str(standard_id), spv_str(revision), spv_str(structure_fingerprint),
			spv_str(identity), ids));

		if (!fingerprint)
			return NULL;

		packet->schema_version = STANDARD_SEMANTIC_SEMANTIC_SCHEMA_VERSION;
		packet->packet_id = sp_cat("pkt-", sp_slice(fingerprint, 0, 16), NULL);
		packet->standard_id = standard_id;
		packet->revision = revision;
		packet->identity = identity;
		packet->supporting_source_ids = dedupe(supporting);
		packet->approved_by = approval->reviewer;
		packet->approved_at = approval->reviewed_at;
		set->packets->push(packet);
	}

	return set;
}

/**
 * @brief Tells whether every string of a list is in a set.
 *
 * @param items  Strings.
 * @param set    Set to test against.
 * @return true when set(items) <= set.
 */

static bool strv_subset(const Strv *items, const Set *set)
{
	size_t i;

	for (i = 0; i < items->len; i++) {
		if (!Set::has(set, items->items[i]))
			return false;
	}

	return true;
}

/**
 * @brief Checks the structural integrity of the definitions.
 *
 * Not implementation compliance: only that every definition pins the current
 * fingerprints, names a known candidate, has a bit order and a human
 * approver, and that its fields are consistent, sourced, on the ruler when
 * measured, in a resolvable word and free of overlap within a word.
 *
 * @param semantics              Semantic set to check.
 * @param structures             Structure set the definitions came from.
 * @param source_ids             Every canonical source id of the corpus.
 * @param corpus_fingerprint     Fingerprint of the current corpus.
 * @param layout_fingerprint     Fingerprint of the current layout.
 * @param structure_fingerprint  Fingerprint of the current structures.
 * @return 0 when the set is sound; -1 with a pending error otherwise.
 * @exception StandardSemanticError naming the first inconsistency found.
 */

int standard_semantic_validate_semantics(const StandardSemanticSet *semantics,
					 const StandardStructureSet *structures,
					 const Set *source_ids,
					 const char *corpus_fingerprint,
					 const char *layout_fingerprint,
					 const char *structure_fingerprint)
{
	Set *candidates = Set::create(), *known = Set::create();
	size_t i, j;

	for (i = 0; i < structures->bitfields->len; i++)
		Set::add(candidates, ((const StandardBitfieldCandidate *)
						structures->bitfields->items[i])->bitfield_id);

	for (i = 0; i < semantics->bitfields->len; i++)
		Set::add(known, ((const StandardBitfieldDefinition *)
					   semantics->bitfields->items[i])->definition_id);

	for (i = 0; i < semantics->bitfields->len; i++) {
		const StandardBitfieldDefinition *definition = static_cast<const StandardBitfieldDefinition*>(semantics->bitfields->items[i]);
		Map *seen = Map::create();

		if (!sp_streq(definition->corpus_fingerprint, corpus_fingerprint))
			return SP_RAISE_INT(&StandardSemanticError,
					    "definition pins a stale corpus fingerprint");

		if (!sp_streq(definition->layout_fingerprint, layout_fingerprint))
			return SP_RAISE_INT(&StandardSemanticError,
					    "definition pins a stale layout fingerprint");

		if (!sp_streq(definition->structure_fingerprint, structure_fingerprint))
			return SP_RAISE_INT(&StandardSemanticError,
					    "definition pins a stale structure fingerprint");

		if (!Set::has(candidates, definition->source_bitfield_candidate_id))
			return SP_RAISE_INT(&StandardSemanticError,
					    "definition names an unknown candidate");

		if (definition->bit_order == BIT_ORDER_UNKNOWN)
			return SP_RAISE_INT(&StandardSemanticError, "definition has no bit order");

		if (standard_semantic_assistant_identity()->match(
				sp_strip(sp_or(definition->approved_by, ""))))
			return SP_RAISE_INT(&StandardSemanticError,
					    "definition was approved by an assistant");

		for (j = 0; j < definition->fields->len; j++) {
			const StandardFieldDefinition *field = static_cast<const StandardFieldDefinition*>(definition->fields->items[j]);
			int64_t span = field->msb - field->lsb;
			sp_val *bounds = int_range(field->lsb, field->msb + 1);
			Set *occupied;
			char *key;

			if (field->width != (span < 0 ? -span : span) + 1)
				return SP_RAISE_INT(&StandardSemanticError,
						    "field width does not match its bounds");

			if (!ints_subset(field->covered_bit_labels, bounds) ||
			    !ints_subset(bounds, field->covered_bit_labels))
				return SP_RAISE_INT(&StandardSemanticError,
						    "field bounds do not match its labels");

			if (field->position_source == POSITION_SOURCE_UNKNOWN)
				return SP_RAISE_INT(&StandardSemanticError,
						    "field has no position source");

			/*
			 * A measured position that is not on the ruler was
			 * measured against nothing. A stated position answers to
			 * the text, not to a ruler the extractor may only have
			 * seen a piece of.
			 */

			if (field->position_source == POSITION_SOURCE_GEOMETRIC_RULER &&
			    !ints_subset(field->covered_bit_labels, definition->visible_bit_labels))
				return SP_RAISE_INT(&StandardSemanticError,
						    "field lies outside the ruler");

			if (field->position_source == POSITION_SOURCE_STATED_RANGE &&
			    sp_empty(field->stated_range_text))
				return SP_RAISE_INT(&StandardSemanticError,
						    "stated field does not name its range");

			if (!strv_subset(field->supporting_source_ids, source_ids))
				return SP_RAISE_INT(&StandardSemanticError,
						    "field cites an unknown canonical source");

			if (!field->supporting_source_ids->len)
				return SP_RAISE_INT(&StandardSemanticError,
						    "field has no canonical source");

			if (field->provenance_grades->contains(
					     provenance_quality_str(PROVENANCE_QUALITY_UNRESOLVED)))
				return SP_RAISE_INT(&StandardSemanticError,
						    "field rests on unresolved provenance");

			if (field->word_association_source == ASSOCIATION_SOURCE_UNKNOWN)
				return SP_RAISE_INT(&StandardSemanticError,
						    "field belongs to no resolvable word");

			key = word_key(field->word_index, field->word_label);
			occupied = static_cast<Set*>(seen->get(key));

			if (!occupied) {
				occupied = Set::create();
				seen->set(key, occupied);
			}

			if (meets_bits(occupied, field->lsb, field->msb))
				return SP_RAISE_INT(&StandardSemanticError,
						    "fields overlap within a word");

			add_bits(occupied, field->lsb, field->msb);
		}
	}

	for (i = 0; i < semantics->packets->len; i++) {
		const StandardPacketDefinition *packet = static_cast<const StandardPacketDefinition*>(semantics->packets->items[i]);

		if (!strv_subset(packet->bitfield_definition_ids, known))
			return SP_RAISE_INT(&StandardSemanticError,
					    "packet names an unknown definition");

		if (!strv_subset(packet->supporting_source_ids, source_ids))
			return SP_RAISE_INT(&StandardSemanticError,
					    "packet cites an unknown canonical source");
	}

	return 0;
}
