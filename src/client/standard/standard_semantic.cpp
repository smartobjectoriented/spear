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

const struct sp_strv *standard_semantic_approving_verdicts(void)
{
	static struct sp_strv *verdicts;

	if (!verdicts)
		verdicts = sp_strv_of("PASS", "ACCEPTABLE_WARNING", NULL);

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

const struct sp_re *standard_semantic_assistant_identity(void)
{
	return sp_re_compile("^(?:claude|assistant|model|gpt|llm)\\b", SP_RE_I);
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
	return sp_datetime_now_iso(true, "seconds");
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

static bool add_bits(struct sp_set *set, int64_t lsb, int64_t msb)
{
	bool clash = false;
	int64_t bit;

	for (bit = lsb; bit <= msb; bit++) {
		if (!sp_set_add(set, sp_int_str(bit)))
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

static bool meets_bits(const struct sp_set *set, int64_t lsb, int64_t msb)
{
	int64_t bit;

	for (bit = lsb; bit <= msb; bit++) {
		if (sp_set_has(set, sp_int_str(bit)))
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

static struct sp_strv *dedupe(const struct sp_strv *v)
{
	return sp_strv_unique(v);
}

/* ------------------------------------------------------------------------ */
/* Human approval                                                            */
/* ------------------------------------------------------------------------ */

/**
 * @brief Creates an empty approval.
 *
 * The caller fills the fields in, then calls
 * standard_bitfield_approval_validate() before using the approval.
 *
 * @return A zeroed approval with no span role, no reviewed link and the
 *         schema version STANDARD_SEMANTIC_APPROVAL_SCHEMA_VERSION.
 */

struct standard_bitfield_approval *standard_bitfield_approval_new(void)
{
	struct standard_bitfield_approval *self = SP_NEW(struct standard_bitfield_approval);

	self->span_roles = sp_strv_new();
	self->schema_version = STANDARD_SEMANTIC_APPROVAL_SCHEMA_VERSION;
	self->reviewed_links = sp_vec_new();

	return self;
}

/**
 * @brief Checks an approval as its construction requires.
 *
 * @param self  Approval with its fields filled in.
 * @return 0 when the approval is well formed; -1 with a pending error otherwise.
 * @exception StandardSemanticError when the candidate id or the structure
 *            fingerprint is malformed, the verdict or a span role is unknown,
 *            the reviewer is missing or is an assistant identity, the schema
 *            version is newer than this build, or a link is reviewed twice.
 */

int standard_bitfield_approval_validate(const struct standard_bitfield_approval *self)
{
	struct sp_set *seen = sp_set_new();
	size_t i;

	if (!sp_re_fullmatch_p("^bit-[0-9a-f]{16}$", 0, sp_or(self->candidate_id, "")))
		return SP_RAISE_INT(&StandardSemanticError, "malformed bitfield candidate id");

	if (!(sp_streq(self->verdict, "PASS") || sp_streq(self->verdict, "ACCEPTABLE_WARNING") ||
	      sp_streq(self->verdict, "FAIL") || sp_streq(self->verdict, "NEEDS_FOLLOWUP")))
		return SP_RAISE_INT(&StandardSemanticError, "unknown verdict %s",
				    sp_repr(sp_or(self->verdict, "")));

	if (!sp_re_fullmatch_p("^[0-9a-f]{64}$", 0, sp_or(self->structure_fingerprint, "")))
		return SP_RAISE_INT(&StandardSemanticError,
				    "approval must name a structure fingerprint");

	if (sp_empty(self->reviewer) || !*sp_strip(self->reviewer))
		return SP_RAISE_INT(&StandardSemanticError, "approval must name a reviewer");

	/* An assistant pass is recorded elsewhere; it cannot approve. */

	if (sp_re_match(standard_semantic_assistant_identity(), sp_strip(self->reviewer)))
		return SP_RAISE_INT(&StandardSemanticError,
				    "an assistant identity cannot approve a semantic promotion");

	for (i = 0; i < self->span_roles->len; i++) {
		if (!span_role_parse(self->span_roles->items[i], NULL))
			return SP_RAISE_INT(&StandardSemanticError, "unknown span role %s",
					    sp_repr(self->span_roles->items[i]));
	}

	if (self->schema_version > STANDARD_SEMANTIC_APPROVAL_SCHEMA_VERSION)
		return SP_RAISE_INT(&StandardSemanticError,
				    "approval schema v%lld is newer than this build",
				    (long long)self->schema_version);

	for (i = 0; i < self->reviewed_links->len; i++) {
		const struct standard_reviewed_link *link = static_cast<const struct standard_reviewed_link*>(self->reviewed_links->items[i]);

		if (!sp_set_add(seen, link->link_fingerprint))
			return SP_RAISE_INT(&StandardSemanticError,
					    "a link is reviewed twice in one approval");
	}

	return 0;
}

/**
 * @brief Gives the links the reviewer accepted.
 *
 * @param self  Approval.
 * @return Vector of struct standard_reviewed_link *, in review order.
 */

struct sp_vec *
standard_bitfield_approval_accepted_links(const struct standard_bitfield_approval *self)
{
	struct sp_vec *out = sp_vec_new();
	size_t i;

	for (i = 0; i < self->reviewed_links->len; i++) {
		struct standard_reviewed_link *link = static_cast<struct standard_reviewed_link*>(self->reviewed_links->items[i]);

		if (link->accepted)
			sp_vec_push(out, link);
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

struct standard_reviewed_link *
standard_bitfield_approval_reviewed(const struct standard_bitfield_approval *self,
				    const char *cell_id)
{
	size_t i;

	for (i = 0; i < self->reviewed_links->len; i++) {
		struct standard_reviewed_link *link = static_cast<struct standard_reviewed_link*>(self->reviewed_links->items[i]);

		if (sp_streq(link->target_cell_id, cell_id))
			return link;
	}

	return NULL;
}

/**
 * @brief Tells whether the verdict approves the promotion.
 *
 * @param self  Approval.
 * @return true when the verdict is one of standard_semantic_approving_verdicts().
 */

bool standard_bitfield_approval_approves(const struct standard_bitfield_approval *self)
{
	return sp_strv_contains(standard_semantic_approving_verdicts(), self->verdict);
}

/**
 * @brief Serializes an approval.
 *
 * @param self  Approval.
 * @return A dict with one key per field, in declaration order; the reviewed
 *         links are serialized too.
 */

sp_val *standard_bitfield_approval_to_val(const struct standard_bitfield_approval *self)
{
	sp_val *links = spv_list();
	size_t i;

	for (i = 0; i < self->reviewed_links->len; i++)
		spv_append(links, standard_reviewed_link_to_val(static_cast<const struct standard_reviewed_link*>(self->reviewed_links->items[i])));

	return spv_dict_of("candidate_id", spv_str(self->candidate_id),
			   "verdict", spv_str(self->verdict),
			   "reviewer", spv_str(self->reviewer),
			   "reviewed_at", spv_str(self->reviewed_at),
			   "structure_fingerprint", spv_str(self->structure_fingerprint),
			   "span_roles", spv_from_strv(self->span_roles),
			   "packet_identity", str_or_none(self->packet_identity),
			   "notes", str_or_none(self->notes),
			   "schema_version", spv_int(self->schema_version),
			   "reviewed_links", links,
			   "review_evidence_fingerprint",
			   str_or_none(self->review_evidence_fingerprint),
			   "event_id", str_or_none(self->event_id),
			   "supersedes", str_or_none(self->supersedes), NULL);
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
 * @param raw  Dict written by standard_bitfield_approval_to_val().
 * @return The approval; NULL with a pending error on failure.
 * @exception StandardSemanticError when a required key is missing, a value
 *            has the wrong type, a reviewed link is malformed, or the
 *            approval does not validate.
 */

struct standard_bitfield_approval *standard_bitfield_approval_from_val(const sp_val *raw)
{
	struct standard_bitfield_approval *self = standard_bitfield_approval_new();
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
		sp_strv_push(self->span_roles, text_of(item));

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
			return static_cast<struct standard_bitfield_approval*>(sp_raise(&ValueError, "invalid literal for int() with base 10: %s",
					sp_repr(spv_as_str(version))));
	} else {
		return static_cast<struct standard_bitfield_approval*>(malformed(sp_fmt("int() argument must be a string, a bytes-like object "
					"or a real number, not '%s'",
					type_name(version))));
	}

	links = items_of(raw, "reviewed_links");

	if (!links)
		return NULL;

	SPV_LIST_FOREACH(links, item) {
		struct standard_reviewed_link *link = standard_reviewed_link_from_val(item);

		if (!link) {
			if (sp_err_is(&KeyError) || sp_err_is(&TypeError) ||
			    sp_err_is(&ProseRangeError)) {
				const char *detail = sp_strdup(sp_err_msg());

				sp_err_clear();

				return static_cast<struct standard_bitfield_approval*>(malformed(detail));
			}

			return NULL;
		}

		sp_vec_push(self->reviewed_links, link);
	}

	self->review_evidence_fingerprint = optional_text(raw, "review_evidence_fingerprint");
	self->event_id = optional_text(raw, "event_id");
	self->supersedes = optional_text(raw, "supersedes");

	if (standard_bitfield_approval_validate(self) < 0)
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

struct standard_field_definition *standard_field_definition_new(void)
{
	struct standard_field_definition *self = SP_NEW(struct standard_field_definition);

	self->covered_bit_labels = spv_list();
	self->source_cell_ids = sp_strv_new();
	self->supporting_source_ids = sp_strv_new();
	self->provenance_grades = sp_strv_new();
	self->word_association_source = ASSOCIATION_SOURCE_GEOMETRIC_ROW;
	self->position_source = POSITION_SOURCE_GEOMETRIC_RULER;
	self->coordinate_domain = COORDINATE_DOMAIN_WORD_LOCAL;
	self->warnings = sp_strv_new();

	return self;
}

/**
 * @brief Tells whether the field's own label states bits in value coordinates.
 *
 * @param self  Field.
 * @return true when the coordinate domain is value-local.
 */

bool standard_field_definition_value_local(const struct standard_field_definition *self)
{
	return self->coordinate_domain == COORDINATE_DOMAIN_VALUE_LOCAL;
}

/**
 * @brief Serializes a field definition.
 *
 * @param self  Field.
 * @return A dict with one key per field, in declaration order, enums by name.
 */

sp_val *standard_field_definition_to_val(const struct standard_field_definition *self)
{
	sp_val *d = spv_dict();

	spv_set_str(d, "field_id", self->field_id);
	spv_set_str(d, "label", self->label);
	spv_set_str(d, "display_label", self->display_label);
	spv_set_str(d, "normalized_identifier", self->normalized_identifier);
	spv_set_str(d, "semantic_role", semantic_role_str(self->semantic_role));
	spv_set(d, "word_index", self->word_index);
	spv_set_int(d, "msb", self->msb);
	spv_set_int(d, "lsb", self->lsb);
	spv_set_int(d, "width", self->width);
	spv_set(d, "covered_bit_labels", spv_copy(self->covered_bit_labels));
	spv_set(d, "source_cell_ids", spv_from_strv(self->source_cell_ids));
	spv_set(d, "supporting_source_ids", spv_from_strv(self->supporting_source_ids));
	spv_set(d, "provenance_grades", spv_from_strv(self->provenance_grades));
	spv_set(d, "word_label", str_or_none(self->word_label));
	spv_set_str(d, "word_association_source",
		    association_source_str(self->word_association_source));
	spv_set(d, "normative_source_id", str_or_none(self->normative_source_id));
	spv_set(d, "normative_link_fingerprint", str_or_none(self->normative_link_fingerprint));
	spv_set_str(d, "position_source", position_source_str(self->position_source));
	spv_set(d, "stated_range_text", str_or_none(self->stated_range_text));
	spv_set(d, "stated_range_syntax", str_or_none(self->stated_range_syntax));
	spv_set_bool(d, "geometry_conflict", self->geometry_conflict);
	spv_set(d, "geometry_msb", self->geometry_msb);
	spv_set(d, "geometry_lsb", self->geometry_lsb);
	spv_set_str(d, "coordinate_domain", coordinate_domain_str(self->coordinate_domain));
	spv_set(d, "declared_msb", self->declared_msb);
	spv_set(d, "declared_lsb", self->declared_lsb);
	spv_set(d, "value_group_id", str_or_none(self->value_group_id));
	spv_set(d, "value_width", self->value_width);
	spv_set(d, "segment_index", self->segment_index);
	spv_set(d, "segment_count", self->segment_count);
	spv_set(d, "projection_source", str_or_none(self->projection_source));
	spv_set(d, "packing_group_id", str_or_none(self->packing_group_id));
	spv_set(d, "packing_slot", str_or_none(self->packing_slot));
	spv_set(d, "projection_reference", str_or_none(self->projection_reference));
	spv_set(d, "warnings", spv_from_strv(self->warnings));

	return d;
}

/**
 * @brief Creates an empty unresolved label.
 *
 * @return A zeroed label with no declared range.
 */

struct standard_unresolved_label *standard_unresolved_label_new(void)
{
	struct standard_unresolved_label *self = SP_NEW(struct standard_unresolved_label);

	self->cause = UNRESOLVED_CAUSE_NO_DETERMINISTIC_RANGE;

	return self;
}

/**
 * @brief Serializes an unresolved label.
 *
 * @param self  Unresolved label.
 * @return A dict with one key per field, the cause by name.
 */

sp_val *standard_unresolved_label_to_val(const struct standard_unresolved_label *self)
{
	return spv_dict_of("label", spv_str(self->label), "cell_id", spv_str(self->cell_id),
			   "cause", spv_str(unresolved_cause_str(self->cause)),
			   "declared_msb", self->declared_msb, "declared_lsb", self->declared_lsb,
			   NULL);
}

/**
 * @brief Creates an empty unresolved word.
 *
 * @return A zeroed word with empty lists.
 */

struct standard_unresolved_word *standard_unresolved_word_new(void)
{
	struct standard_unresolved_word *self = SP_NEW(struct standard_unresolved_word);

	self->unpositioned_labels = sp_strv_new();
	self->supporting_source_ids = sp_strv_new();
	self->unresolved_labels = sp_vec_new();

	return self;
}

/**
 * @brief Gives the distinct causes of a word's unresolved labels.
 *
 * @param self  Unresolved word.
 * @return The cause names, sorted.
 */

struct sp_strv *standard_unresolved_word_causes(const struct standard_unresolved_word *self)
{
	struct sp_set *causes = sp_set_new();
	size_t i;

	for (i = 0; i < self->unresolved_labels->len; i++) {
		const struct standard_unresolved_label *item = static_cast<const struct standard_unresolved_label*>(self->unresolved_labels->items[i]);

		sp_set_add(causes, unresolved_cause_str(item->cause));
	}

	return sp_set_sorted(causes);
}

/**
 * @brief Serializes an unresolved word.
 *
 * @param self  Unresolved word.
 * @return A dict with one key per field, then "causes".
 */

sp_val *standard_unresolved_word_to_val(const struct standard_unresolved_word *self)
{
	sp_val *labels = spv_list();
	size_t i;

	for (i = 0; i < self->unresolved_labels->len; i++)
		spv_append(labels, standard_unresolved_label_to_val(static_cast<const struct standard_unresolved_label*>(self->unresolved_labels->items[i])));

	return spv_dict_of("word_index", self->word_index,
			   "word_label", str_or_none(self->word_label),
			   "unpositioned_labels", spv_from_strv(self->unpositioned_labels),
			   "supporting_source_ids", spv_from_strv(self->supporting_source_ids),
			   "field_count", spv_int(self->field_count),
			   "unresolved_labels", labels,
			   "causes", spv_from_strv(standard_unresolved_word_causes(self)), NULL);
}

/**
 * @brief Creates an empty bitfield definition.
 *
 * @return A zeroed definition with empty lists, complete in both senses, and
 *         an empty semantic fingerprint.
 */

struct standard_bitfield_definition *standard_bitfield_definition_new(void)
{
	struct standard_bitfield_definition *self = SP_NEW(struct standard_bitfield_definition);

	self->pages = spv_list();
	self->visible_bit_labels = spv_list();
	self->fields = sp_vec_new();
	self->supporting_source_ids = sp_strv_new();
	self->completeness = DEFINITION_COMPLETENESS_COMPLETE;
	self->structural_completeness = STRUCTURAL_COMPLETENESS_STRUCTURALLY_COMPLETE;
	self->unresolved_words = sp_vec_new();
	self->warnings = sp_strv_new();
	self->semantic_fingerprint = "";

	return self;
}

/**
 * @brief Serializes a bitfield definition.
 *
 * @param self  Definition.
 * @return A dict with one key per field, in declaration order, enums by name
 *         and nested definitions serialized.
 */

sp_val *standard_bitfield_definition_to_val(const struct standard_bitfield_definition *self)
{
	sp_val *d = spv_dict(), *fields = spv_list(), *words = spv_list();
	size_t i;

	for (i = 0; i < self->fields->len; i++)
		spv_append(fields, standard_field_definition_to_val(static_cast<const struct standard_field_definition*>(self->fields->items[i])));

	for (i = 0; i < self->unresolved_words->len; i++)
		spv_append(words, standard_unresolved_word_to_val(static_cast<const struct standard_unresolved_word*>(self->unresolved_words->items[i])));

	spv_set_int(d, "schema_version", self->schema_version);
	spv_set_str(d, "definition_id", self->definition_id);
	spv_set_str(d, "standard_id", self->standard_id);
	spv_set_str(d, "revision", self->revision);
	spv_set_str(d, "corpus_fingerprint", self->corpus_fingerprint);
	spv_set_str(d, "layout_fingerprint", self->layout_fingerprint);
	spv_set_str(d, "structure_fingerprint", self->structure_fingerprint);
	spv_set_str(d, "semantic_model_version", self->semantic_model_version);
	spv_set_str(d, "source_bitfield_candidate_id", self->source_bitfield_candidate_id);
	spv_set_str(d, "source_table_id", self->source_table_id);
	spv_set(d, "pages", spv_copy(self->pages));
	spv_set_str(d, "bit_order", bit_order_str(self->bit_order));
	spv_set(d, "visible_bit_labels", spv_copy(self->visible_bit_labels));
	spv_set(d, "fields", fields);
	spv_set(d, "supporting_source_ids", spv_from_strv(self->supporting_source_ids));
	spv_set_str(d, "approved_by", self->approved_by);
	spv_set_str(d, "approved_at", self->approved_at);
	spv_set_str(d, "approval_verdict", self->approval_verdict);
	spv_set_str(d, "provenance_status", self->provenance_status);
	spv_set_str(d, "completeness", definition_completeness_str(self->completeness));
	spv_set_str(d, "structural_completeness",
		    structural_completeness_str(self->structural_completeness));
	spv_set(d, "unresolved_words", words);
	spv_set_int(d, "unresolved_field_count", self->unresolved_field_count);
	spv_set(d, "warnings", spv_from_strv(self->warnings));
	spv_set_str(d, "semantic_fingerprint", self->semantic_fingerprint);

	return d;
}

/**
 * @brief Creates an empty packet definition.
 *
 * @return A zeroed packet with empty lists.
 */

struct standard_packet_definition *standard_packet_definition_new(void)
{
	struct standard_packet_definition *self = SP_NEW(struct standard_packet_definition);

	self->bitfield_definition_ids = sp_strv_new();
	self->supporting_source_ids = sp_strv_new();

	return self;
}

/**
 * @brief Serializes a packet definition.
 *
 * @param self  Packet.
 * @return A dict with one key per field, in declaration order.
 */

sp_val *standard_packet_definition_to_val(const struct standard_packet_definition *self)
{
	return spv_dict_of("schema_version", spv_int(self->schema_version),
			   "packet_id", spv_str(self->packet_id),
			   "standard_id", spv_str(self->standard_id),
			   "revision", spv_str(self->revision),
			   "identity", spv_str(self->identity),
			   "bitfield_definition_ids", spv_from_strv(self->bitfield_definition_ids),
			   "supporting_source_ids", spv_from_strv(self->supporting_source_ids),
			   "approved_by", spv_str(self->approved_by),
			   "approved_at", spv_str(self->approved_at), NULL);
}

/**
 * @brief Creates an empty semantic set.
 *
 * @return A set with no bitfield, no packet and nothing blocked.
 */

struct standard_semantic_set *standard_semantic_set_new(void)
{
	struct standard_semantic_set *self = SP_NEW(struct standard_semantic_set);

	self->bitfields = sp_vec_new();
	self->packets = sp_vec_new();
	self->blocked = spv_list();

	return self;
}

/**
 * @brief Serializes the bitfield definitions of a set.
 *
 * @param bitfields  Vector of struct standard_bitfield_definition *.
 * @return A list of their dicts.
 */

static sp_val *bitfields_to_val(const struct sp_vec *bitfields)
{
	sp_val *out = spv_list();
	size_t i;

	for (i = 0; i < bitfields->len; i++)
		spv_append(out, standard_bitfield_definition_to_val(static_cast<const struct standard_bitfield_definition*>(bitfields->items[i])));

	return out;
}

/**
 * @brief Serializes the packet definitions of a set.
 *
 * @param packets  Vector of struct standard_packet_definition *.
 * @return A list of their dicts.
 */

static sp_val *packets_to_val(const struct sp_vec *packets)
{
	sp_val *out = spv_list();
	size_t i;

	for (i = 0; i < packets->len; i++)
		spv_append(out, standard_packet_definition_to_val(static_cast<const struct standard_packet_definition*>(packets->items[i])));

	return out;
}

/**
 * @brief Serializes a semantic set.
 *
 * @param self  Semantic set.
 * @return A dict with "bitfields", "packets" and "blocked".
 */

sp_val *standard_semantic_set_to_val(const struct standard_semantic_set *self)
{
	sp_val *blocked = spv_list(), *item;

	SPV_LIST_FOREACH(self->blocked, item)
		spv_append(blocked, spv_copy(item));

	return spv_dict_of("bitfields", bitfields_to_val(self->bitfields),
			   "packets", packets_to_val(self->packets), "blocked", blocked, NULL);
}

/**
 * @brief Identifies a semantic set by its content.
 *
 * @param semantics  Semantic set.
 * @return SHA-256, in hex, of the canonical JSON of the schema version, the
 *         model version, the bitfields and the packets.
 */

char *standard_semantic_semantic_fingerprint(const struct standard_semantic_set *semantics)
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
	return sp_upper(sp_strip_chars(sp_re_sub_p("[^A-Za-z0-9]+", 0, "_", label, 0), "_"));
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

struct standard_unresolved_label *standard_semantic_unresolved_label_of(const sp_val *cell,
									 const sp_val *ruler_labels,
									 int64_t word_width)
{
	struct standard_unresolved_label *label = standard_unresolved_label_new();
	struct range_context *context = range_context_new();
	struct sp_vec *ranges;
	size_t i;

	if (!spv_has(cell, "text"))
		return static_cast<struct standard_unresolved_label*>(sp_raise(&KeyError, "'text'"));

	if (!spv_has(cell, "cell_id"))
		return static_cast<struct standard_unresolved_label*>(sp_raise(&KeyError, "'cell_id'"));

	context->in_bitfield_region = true;
	context->ruler_labels = spv_copy(ruler_labels);
	context->word_width = word_width ? word_width : STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH;
	label->label = sp_strip(text_of(spv_get(cell, "text")));
	label->cell_id = text_of(spv_get(cell, "cell_id"));
	ranges = standard_stated_range_parse_stated_ranges(label->label, context);

	if (!ranges)
		return NULL;

	for (i = 0; i < ranges->len; i++) {
		const struct parsed_bit_range *item = static_cast<const struct parsed_bit_range*>(ranges->items[i]);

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
 * @param self  Position.
 * @return msb - lsb + 1.
 */

int64_t standard_semantic_position_width(const struct standard_semantic_position *self)
{
	return self->msb - self->lsb + 1;
}

/**
 * @brief Gives the bits the label declares.
 *
 * @param self  Position.
 * @param msb   Receives the declared msb, or the physical one when none is declared.
 * @param lsb   Receives the declared lsb, or the physical one when none is declared.
 */

void standard_semantic_position_declared(const struct standard_semantic_position *self,
					 int64_t *msb, int64_t *lsb)
{
	*msb = self->declared_msb ? spv_as_int(self->declared_msb, 0) : self->msb;
	*lsb = self->declared_lsb ? spv_as_int(self->declared_lsb, 0) : self->lsb;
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

static struct standard_semantic_position *position_new(int64_t msb, int64_t lsb, sp_val *covered,
						       enum position_source source)
{
	struct standard_semantic_position *self = SP_NEW(struct standard_semantic_position);

	self->msb = msb;
	self->lsb = lsb;
	self->covered = covered;
	self->source = source;
	self->warnings = sp_strv_new();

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

static struct standard_semantic_position *geometric_position(const sp_val *covered,
							     const sp_val *labels,
							     int64_t word_width)
{
	struct standard_semantic_position *position;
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
		sp_strv_push(position->warnings, STANDARD_SEMANTIC_PARTIAL_RULER_WARNING);

	return position;
}

/**
 * @brief Finds the stated range that states exactly a pair of bits.
 *
 * @param ranges  Vector of struct standard_stated_bit_range *.
 * @param msb     Highest bit wanted.
 * @param lsb     Lowest bit wanted.
 * @return The first such range, or NULL.
 */

static struct standard_stated_bit_range *range_stating(const struct sp_vec *ranges, int64_t msb,
						       int64_t lsb)
{
	size_t i;

	for (i = 0; i < ranges->len; i++) {
		struct standard_stated_bit_range *item = static_cast<struct standard_stated_bit_range*>(ranges->items[i]);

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

struct standard_semantic_position *
standard_semantic_resolve_position(const char *text, const char *cell_id,
				   const struct sp_strv *source_ids, const char *provenance,
				   const sp_val *covered_labels, const sp_val *ruler_labels,
				   const struct standard_semantic_resolve_position_opts *opts,
				   const char **why, bool *blocking)
{
	struct standard_semantic_resolve_position_opts defaults = { 0 };
	struct range_context *context = range_context_new();
	struct standard_semantic_position *position, *geometry;
	struct standard_stated_bit_range *stated;
	struct sp_vec *ranges, *usable;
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
		const struct standard_packed_slot *packed = opts->packed;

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

	if (opts->segment && standard_value_segment_value_local(opts->segment)) {
		const struct standard_value_segment *segment = opts->segment;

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

	usable = sp_vec_new();

	for (i = 0; i < ranges->len; i++) {
		if (standard_stated_bit_range_promotable(static_cast<const struct standard_stated_bit_range*>(ranges->items[i])))
			sp_vec_push(usable, ranges->items[i]);
	}

	if (usable->len > 1) {
		*why = "the label states more than one bit range";

		return NULL;
	}

	if (usable->len && opts->prose) {
		const struct standard_stated_bit_range *first = static_cast<const struct standard_stated_bit_range*>(usable->items[0]);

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
		stated = static_cast<struct standard_stated_bit_range*>(usable->items[0]);
		geometry = geometric_position(covered_labels, ruler_labels, word_width);
		position = position_new(stated->high_bit, stated->low_bit,
					int_range(stated->low_bit, stated->high_bit + 1),
					POSITION_SOURCE_STATED_RANGE);
		position->stated = stated;
		position->geometry_msb = geometry ? spv_int(geometry->msb) : NULL;
		position->geometry_lsb = geometry ? spv_int(geometry->lsb) : NULL;
		position->warnings = sp_strv_copy(stated->warnings);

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
		const struct standard_stated_bit_range *first = static_cast<const struct standard_stated_bit_range*>(ranges->items[0]);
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
	struct sp_vec *fields;  /**< struct standard_field_definition *. */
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

static struct word_group *group_for(struct sp_map *groups, sp_val *word_index,
				    const char *word_label)
{
	char *key = word_key(word_index, word_label);
	struct word_group *group = static_cast<struct word_group*>(sp_map_get(groups, key));

	if (!group) {
		group = SP_NEW(struct word_group);
		group->word_index = word_index;
		group->word_label = word_label;
		group->key = key;
		group->fields = sp_vec_new();
		group->named = spv_list();
		sp_map_set(groups, key, group);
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
	return strcmp(((const struct standard_unresolved_label *)a)->label,
		      ((const struct standard_unresolved_label *)b)->label);
}

/**
 * @brief Gives the association of a cell, or the shared unresolved one.
 *
 * @param associations  Cell id to struct standard_word_association *.
 * @param cell_id       Cell, or NULL.
 * @return The association.
 */

static const struct standard_word_association *association_of(const struct sp_map *associations,
							       const char *cell_id)
{
	const struct standard_word_association *found =
		static_cast<const struct standard_word_association*>(cell_id ? sp_map_get(associations, cell_id) : NULL);

	return found ? found : standard_word_association_unresolved();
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

static struct standard_bitfield_definition *refuse(sp_val **blocked, const char *candidate_id,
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

static struct sp_set *key_set(const struct sp_map *map)
{
	return sp_set_from_strv(sp_map_keys(map));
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

struct standard_bitfield_definition *
standard_semantic_promote_bitfield(const struct standard_bitfield_candidate *candidate,
				   const struct standard_table_candidate *table,
				   const struct standard_bitfield_approval *approval,
				   const char *standard_id, const char *revision,
				   const char *corpus_fingerprint, const char *layout_fingerprint,
				   const char *structure_fingerprint,
				   const struct standard_semantic_promote_bitfield_opts *opts,
				   sp_val **blocked)
{
	struct standard_semantic_promote_bitfield_opts defaults = { 0 };
	const char *id = candidate->bitfield_id;
	struct sp_map *available, *packed, *associations, *segments, *groups, *accepted, *links;
	struct sp_map *by_word, *by_orphan, *universe_map;
	struct sp_vec *pairs, *originals, *entries, *fields, *sorted_words, *universe;
	struct sp_vec *unresolved_words;
	struct sp_strv *roles, *warnings, *supporting, *unresolved, *keys;
	struct sp_set *value_cells, *field_cells;
	struct standard_bitfield_definition *definition;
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

	if (!standard_bitfield_approval_approves(approval))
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
		spv_append(labels, spv_int(((const struct standard_bit_label *)
						    candidate->bit_labels->items[i])->value));

	order = standard_semantic_bit_order_of(labels);

	if (order == BIT_ORDER_UNKNOWN)
		return refuse(blocked, id, "AMBIGUOUS_BIT_ORDER",
			      "the ruler is not a single ascending or descending run");

	available = opts->prose_links ? sp_map_copy(opts->prose_links) : sp_map_new();
	payload = standard_bitfield_candidate_to_val(candidate);
	table_payload = standard_table_candidate_to_val(table);
	associations = standard_word_association_associate_words(table_payload);

	if (!associations)
		return NULL;

	/*
	 * A role list classifies what the diagram shows, and only that. A label
	 * stating bits of a wider value becomes classifiable only once its other
	 * half is proved, so the pairing runs before the reviewer's role list is
	 * counted against the candidates.
	 */

	packed = opts->packed_slots ? sp_map_copy(opts->packed_slots) : sp_map_new();
	pairs = standard_value_pair_value_local_pairs(payload, table_payload, word_width, &refusals);

	if (!pairs)
		return NULL;

	segments = sp_map_new();
	groups = sp_map_new();

	for (i = 0; i < pairs->len; i++) {
		struct standard_value_pair *pair = static_cast<struct standard_value_pair*>(pairs->items[i]);
		struct sp_map *by_cell = standard_value_pair_by_cell(pair);
		struct sp_strv *cell_ids = standard_value_pair_cell_ids(pair);
		const char *cell_id;
		void *segment;

		SP_MAP_FOREACH(by_cell, cell_id, segment)
			sp_map_set(segments, cell_id, segment);

		for (j = 0; j < cell_ids->len; j++)
			sp_map_set(groups, cell_ids->items[j], pair);
	}

	value_cells = key_set(segments);
	originals = standard_word_association_field_candidates(payload, table_payload, opts->words,
								NULL, value_cells);

	if (!originals)
		return NULL;

	if (approval->span_roles->len != originals->len)
		return refuse(blocked, id, "SPANS_NOT_CLASSIFIED",
			      sp_fmt("the candidate has %zu diagram field candidates; "
				     "the approval classifies %zu",
				     originals->len, approval->span_roles->len));

	accepted = sp_map_new();
	keys = sp_strv_sorted(sp_map_keys(available));

	for (i = 0; i < keys->len; i++) {
		const char *cell_id = keys->items[i];
		const struct standard_normative_range_link *link = static_cast<const struct standard_normative_range_link*>(sp_map_get(available, cell_id));
		struct standard_reviewed_link *decision =
			standard_bitfield_approval_reviewed(approval, cell_id);

		/* Silence is not consent. */

		if (!decision)
			return refuse(blocked, id, "PROSE_LINK_NOT_REVIEWED",
				      sp_fmt("normative link %s positions %s and the approval "
					     "does not review it",
					     link->link_fingerprint, sp_repr(link->target_label)));

		if (!standard_reviewed_link_matches(decision, link))
			return refuse(blocked, id, "STALE_PROSE_LINK",
				      sp_fmt("normative link for %s no longer matches the "
					     "evidence the reviewer accepted",
					     sp_repr(link->target_label)));

		if (decision->accepted)
			sp_map_set(accepted, cell_id, decision);
	}

	for (i = 0; i < approval->reviewed_links->len; i++) {
		const struct standard_reviewed_link *decision = static_cast<const struct standard_reviewed_link*>(approval->reviewed_links->items[i]);

		if (!sp_map_has(available, decision->target_cell_id))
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

	links = sp_map_new();
	keys = sp_map_keys(accepted);

	for (i = 0; i < keys->len; i++)
		sp_map_set(links, keys->items[i], sp_map_get(available, keys->items[i]));

	entries = standard_word_association_field_candidates(payload, table_payload, opts->words,
							      key_set(links), value_cells);

	if (!entries)
		return NULL;

	roles = sp_strv_copy(approval->span_roles);

	for (i = originals->len; i < entries->len; i++) {
		const struct field_candidate *entry = static_cast<const struct field_candidate*>(entries->items[i]);
		const struct standard_reviewed_link *decision =
			static_cast<const struct standard_reviewed_link*>(entry->cell_id ? sp_map_get(accepted, entry->cell_id) : NULL);

		if (!decision)
			return static_cast<struct standard_bitfield_definition*>(sp_raise(&KeyError, "%s", sp_repr(sp_or(entry->cell_id, ""))));

		sp_strv_push(roles, decision->role);
	}

	fields = sp_vec_new();
	warnings = sp_strv_new();
	supporting = sp_strv_new();
	unresolved = sp_strv_new();

	for (i = 0; i < entries->len && i < roles->len; i++) {
		const struct field_candidate *entry = static_cast<const struct field_candidate*>(entries->items[i]);
		const struct standard_word_association *association;
		struct standard_semantic_resolve_position_opts resolve = { 0 };
		struct standard_semantic_position *position;
		const struct standard_normative_range_link *link;
		const struct standard_value_segment *segment;
		const struct standard_value_pair *pair;
		const struct standard_packed_slot *slot;
		struct standard_field_definition *field;
		const struct standard_stated_bit_range *stated;
		enum semantic_role semantic;
		enum span_role role;
		const char *why, *label_text;
		int64_t index = entry->index, declared_msb, declared_lsb;
		bool blocking;
		sp_val *identity;
		struct sp_strv *field_warnings;

		if (!span_role_parse(roles->items[i], &role))
			return static_cast<struct standard_bitfield_definition*>(sp_raise(&ValueError, "%s is not a valid SpanRole",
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

		if (!standard_word_association_resolved(association))
			return refuse(blocked, id, "WORD_ASSOCIATION_UNRESOLVED",
				      sp_fmt("field candidate %lld belongs to no resolvable word (%s)",
					     (long long)index,
					     association->warnings->len
						     ? sp_join(", ", association->warnings)
						     : "no word evidence"));

		link = static_cast<const struct standard_normative_range_link*>(sp_map_get(links, entry->cell_id));
		segment = static_cast<const struct standard_value_segment*>(sp_map_get(segments, entry->cell_id));
		pair = static_cast<const struct standard_value_pair*>(sp_map_get(groups, entry->cell_id));
		slot = static_cast<const struct standard_packed_slot*>(sp_map_get(packed, entry->cell_id));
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
			sp_strv_push(unresolved, sp_fmt("field candidate %lld: %s", (long long)index,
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

		standard_semantic_position_declared(position, &declared_msb, &declared_lsb);
		label_text = stated ? stated->display_label : entry->text;
		field = standard_field_definition_new();
		field->field_id = sp_cat("fld-", sp_slice(fingerprint, 0, 16), NULL);
		field->label = entry->text;
		field->display_label = label_text;
		field->normalized_identifier = normalized_identifier(label_text);
		field->semantic_role = semantic;
		field->word_index = association->word_index;
		field->msb = position->msb;
		field->lsb = position->lsb;
		field->width = standard_semantic_position_width(position);
		field->covered_bit_labels = spv_copy(position->covered);
		sp_strv_push(field->source_cell_ids, entry->cell_id);
		field->supporting_source_ids = sp_strv_copy(entry->source_ids);
		sp_strv_push(field->provenance_grades, entry->provenance);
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
		field->stated_range_syntax = stated ? syntax_kind_str(stated->syntax_kind) : NULL;
		field->geometry_conflict = stated && stated->geometry_conflict;
		field->geometry_msb = position->geometry_msb;
		field->geometry_lsb = position->geometry_lsb;

		if (slot && slot->slot == PACKING_SLOT_HIGH_SLOT)
			field->coordinate_domain = COORDINATE_DOMAIN_VALUE_LOCAL;
		else if (segment)
			field->coordinate_domain = standard_value_segment_coordinate_domain(segment);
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
		field->segment_count = pair ? spv_int(standard_value_pair_segment_count(pair)) : NULL;

		if (position->source == POSITION_SOURCE_VALUE_LOCAL_PROJECTION)
			field->projection_source = pair->projection_source;
		else if (slot)
			field->projection_source = slot->authority;

		field->packing_group_id = slot ? slot->packing_group_id : NULL;
		field->packing_slot = slot ? packing_slot_str(slot->slot) : NULL;
		field->projection_reference = slot ? slot->cross_reference : NULL;
		field_warnings = sp_strv_copy(entry->warnings);
		sp_strv_extend(field_warnings, position->warnings);
		field->warnings = dedupe(field_warnings);
		sp_vec_push(fields, field);
		sp_strv_extend(supporting, entry->source_ids);
	}

	if (!fields->len)
		return refuse(blocked, id,
			      unresolved->len ? "NO_RESOLVED_FIELD_POSITION" : "NO_PROMOTABLE_SPAN",
			      unresolved->len ? unresolved->items[0]
					      : "no candidate was classified as a field");

	sp_strv_extend(warnings, unresolved);

	/* Bits are local to their word, so only fields sharing a word can collide. */

	by_word = sp_map_new();

	for (i = 0; i < fields->len; i++) {
		struct standard_field_definition *field = static_cast<struct standard_field_definition*>(fields->items[i]);

		sp_vec_push(group_for(by_word, field->word_index, field->word_label)->fields, field);
	}

	sorted_words = sp_map_values(by_word);
	sp_vec_sort(sorted_words, cmp_word_key, NULL);

	for (i = 0; i < sorted_words->len; i++) {
		const struct word_group *word = static_cast<const struct word_group*>(sorted_words->items[i]);
		struct sp_set *occupied = sp_set_new();

		for (j = 0; j < word->fields->len; j++) {
			const struct standard_field_definition *field = static_cast<const struct standard_field_definition*>(word->fields->items[j]);

			if (meets_bits(occupied, field->lsb, field->msb))
				return refuse(blocked, id, "OVERLAPPING_FIELDS",
					      sp_fmt("fields overlap in word %s",
						     word_name(word->word_index, word->word_label)));

			add_bits(occupied, field->lsb, field->msb);
		}

		/* Gaps are the document's, and are left exactly as they are. */

		if ((int64_t)sp_set_len(occupied) <
		    int_extreme(labels, true) - int_extreme(labels, false) + 1)
			sp_strv_push(warnings,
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
	orphans = standard_word_association_unpositioned_labels(payload, table_payload,
								 opts->words);

	if (!orphans)
		return NULL;

	field_cells = sp_set_new();

	for (i = 0; i < fields->len; i++)
		sp_set_add(field_cells, ((const struct standard_field_definition *)fields->items[i])
						->source_cell_ids->items[0]);

	orphaned = spv_list();

	SPV_LIST_FOREACH(orphans, cell) {
		if (!sp_set_has(field_cells, text_of(spv_get(cell, "cell_id"))))
			spv_append(orphaned, cell);
	}

	by_orphan = sp_map_new();

	SPV_LIST_FOREACH(orphaned, cell) {
		const struct standard_word_association *association =
			association_of(associations, text_of(spv_get(cell, "cell_id")));

		spv_append(group_for(by_orphan, association->word_index,
				     association->word_label)->named,
			   cell);
	}

	universe_map = sp_map_new();

	{
		const char *key;
		void *value;

		SP_MAP_FOREACH(by_word, key, value) {
			const struct word_group *word = static_cast<const struct word_group*>(value);
			struct word_group *merged = group_for(universe_map, word->word_index,
							      word->word_label);

			sp_vec_extend(merged->fields, word->fields);
		}

		SP_MAP_FOREACH(by_orphan, key, value) {
			const struct word_group *word = static_cast<const struct word_group*>(value);
			struct word_group *merged = group_for(universe_map, word->word_index,
							      word->word_label);

			spv_extend(merged->named, word->named);
		}

		(void)key;
	}

	universe = sp_map_values(universe_map);
	sp_vec_sort(universe, cmp_word_index, NULL);
	unresolved_words = sp_vec_new();

	for (i = 0; i < universe->len; i++) {
		const struct word_group *word = static_cast<const struct word_group*>(universe->items[i]);
		struct sp_set *occupied = sp_set_new(), *sources = sp_set_new();
		struct standard_unresolved_word *record;
		struct sp_vec *classified = sp_vec_new();
		struct sp_strv *texts = sp_strv_new();
		const char *name;
		size_t named = spv_len(word->named), deferred = 0;
		int64_t unclaimed;

		for (j = 0; j < word->fields->len; j++) {
			const struct standard_field_definition *field = static_cast<const struct standard_field_definition*>(word->fields->items[j]);

			add_bits(occupied, field->lsb, field->msb);
		}

		if ((int64_t)sp_set_len(occupied) >= word_width || !named)
			continue;

		structural = STRUCTURAL_COMPLETENESS_STRUCTURALLY_INCOMPLETE;
		name = word_name(word->word_index, word->word_label);

		SPV_LIST_FOREACH(word->named, cell) {
			struct standard_unresolved_label *item =
				standard_semantic_unresolved_label_of(cell, labels, word_width);

			if (!item)
				return NULL;

			sp_vec_push(classified, item);
		}

		sp_vec_sort(classified, cmp_unresolved_label, NULL);

		for (j = 0; j < classified->len; j++) {
			const struct standard_unresolved_label *item = static_cast<const struct standard_unresolved_label*>(classified->items[j]);

			if (item->cause == UNRESOLVED_CAUSE_VALUE_LOCAL_DEFERRED)
				deferred++;
		}

		unclaimed = word_width - (int64_t)sp_set_len(occupied);

		/*
		 * The sentence for a word of plain unpositioned labels stays as
		 * it was; a deferred value-local label earns its own clause.
		 */

		if (deferred != named || !deferred)
			sp_strv_push(warnings, sp_fmt("word %s has %lld unclaimed bit(s) and %zu "
						      "label(s) the diagram never positions",
						      name, (long long)unclaimed, named - deferred));
		else
			sp_strv_push(warnings, sp_fmt("word %s has %lld unclaimed bit(s) and %zu "
						      "value-local label(s) not yet projected",
						      name, (long long)unclaimed, deferred));

		if (deferred && deferred != named)
			sp_strv_push(warnings, sp_fmt("word %s also has %zu value-local label(s) "
						      "not yet projected",
						      name, deferred));

		SPV_LIST_FOREACH(word->named, cell) {
			sp_val *value;

			sp_strv_push(texts, sp_strip(text_of(spv_get(cell, "text"))));

			SPV_LIST_FOREACH(spv_get(cell, "source_ids"), value)
				sp_set_add(sources, text_of(value));
		}

		record = standard_unresolved_word_new();
		record->word_index = word->word_index;
		record->word_label = word->word_label;
		record->unpositioned_labels = sp_strv_sorted(texts);
		record->supporting_source_ids = sp_set_sorted(sources);
		record->field_count = (int64_t)word->fields->len;
		record->unresolved_labels = classified;
		sp_vec_push(unresolved_words, record);
	}

	if (!standard_stated_range_ruler_is_trusted(labels, word_width))
		sp_strv_push(warnings, STANDARD_SEMANTIC_RULER_FRAGMENTED);

	for (i = 0; i < fields->len; i++) {
		const struct standard_field_definition *field = static_cast<const struct standard_field_definition*>(fields->items[i]);

		if (field->word_association_source == ASSOCIATION_SOURCE_GEOMETRIC_ROW)
			geometric_row = true;
	}

	/*
	 * A claim about several words resting on horizontal bands is the very
	 * thing that produced false overlaps before.
	 */

	if (geometric_row && sp_map_len(by_word) > 1) {
		sp_strv_push(warnings, "word identity for a multi-word definition rests on geometry");
		sp_strv_push(unresolved, "multi-word grouping is geometric, not stated");
	}

	field_ids = spv_list();

	for (i = 0; i < fields->len; i++)
		spv_append(field_ids, spv_str(((const struct standard_field_definition *)
						       fields->items[i])->field_id));

	fingerprint = standard_schema_sha256_json(spv_list_of(
		5, spv_str(id), spv_str(corpus_fingerprint), spv_str(layout_fingerprint),
		spv_str(structure_fingerprint), field_ids));

	if (!fingerprint)
		return NULL;

	definition = standard_bitfield_definition_new();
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
	fingerprint = standard_schema_sha256_json(standard_bitfield_definition_to_val(definition));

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
	return strcmp(((const struct standard_reviewed_link *)a)->link_fingerprint,
		      ((const struct standard_reviewed_link *)b)->link_fingerprint);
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
 * @param originals              Vector of struct field_candidate *, in the
 *                               order they were shown.
 * @param roles                  Role given to each of @p originals.
 * @param associations           Cell id to struct standard_word_association *.
 * @param reviewed_links         Vector of struct standard_reviewed_link *.
 * @param value_segments         Cell id to struct standard_value_segment *;
 *                               NULL reads as empty.
 * @param packed_slots           Cell id to struct standard_packed_slot *; NULL
 *                               reads as empty.
 * @return A dict with "model", "approval_schema", "candidate", "structure",
 *         "candidates" and "links"; NULL with a pending error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

sp_val *standard_semantic_review_evidence(const char *candidate_id,
					  const char *structure_fingerprint, const sp_val *table,
					  const struct sp_vec *originals,
					  const struct sp_strv *roles,
					  const struct sp_map *associations,
					  const struct sp_vec *reviewed_links,
					  const struct sp_map *value_segments,
					  const struct sp_map *packed_slots)
{
	sp_val *canonical = canonical_texts(table), *candidates = spv_list(), *links = spv_list();
	struct sp_vec *sorted_links;
	size_t i;

	if (!canonical)
		return NULL;

	for (i = 0; i < originals->len && i < roles->len; i++) {
		const struct field_candidate *entry = static_cast<const struct field_candidate*>(originals->items[i]);
		const struct standard_word_association *association =
			association_of(associations, entry->cell_id);
		const struct standard_value_segment *segment =
			static_cast<const struct standard_value_segment*>(entry->cell_id && value_segments ? sp_map_get(value_segments, entry->cell_id)
							 : NULL);
		const struct standard_packed_slot *slot =
			static_cast<const struct standard_packed_slot*>(entry->cell_id && packed_slots ? sp_map_get(packed_slots, entry->cell_id)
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

	sorted_links = reviewed_links ? sp_vec_copy(reviewed_links) : sp_vec_new();
	sp_vec_sort(sorted_links, cmp_link_fingerprint, NULL);

	for (i = 0; i < sorted_links->len; i++) {
		const struct standard_reviewed_link *link = static_cast<const struct standard_reviewed_link*>(sorted_links->items[i]);
		sp_val *bound = spv_copy(standard_reviewed_link_bound(link));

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
 * @param originals              Vector of struct field_candidate *.
 * @param roles                  Role given to each of @p originals.
 * @param associations           Cell id to struct standard_word_association *.
 * @param reviewed_links         Vector of struct standard_reviewed_link *.
 * @param value_segments         Cell id to struct standard_value_segment *, or NULL.
 * @param packed_slots           Cell id to struct standard_packed_slot *, or NULL.
 * @return SHA-256, in hex, of the canonical JSON of the evidence; NULL with a
 *         pending error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

char *standard_semantic_review_evidence_fingerprint(const char *candidate_id,
						    const char *structure_fingerprint,
						    const sp_val *table,
						    const struct sp_vec *originals,
						    const struct sp_strv *roles,
						    const struct sp_map *associations,
						    const struct sp_vec *reviewed_links,
						    const struct sp_map *value_segments,
						    const struct sp_map *packed_slots)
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

static struct sp_set *cited_sources(const sp_val *table)
{
	struct sp_set *cited = sp_set_new();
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
				sp_set_add(cited, text_of(value));
		}
	}

	return cited;
}

/**
 * @brief Gives the sections of the cited units, without repeats.
 *
 * @param cited  Source ids the diagram cites.
 * @param units  Vector of struct standard_document_unit *.
 * @return The non-empty sections of the cited units that are known.
 */

static struct sp_set *cited_sections(const struct sp_set *cited, const struct sp_vec *units)
{
	struct sp_map *by_id = sp_map_new();
	struct sp_set *sections = sp_set_new();
	struct sp_strv *values = sp_set_items(cited);
	size_t i;

	for (i = 0; i < units->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(units->items[i]);

		sp_map_set(by_id, sp_or(unit->source_id, ""), (void *)unit);
	}

	for (i = 0; i < values->len; i++) {
		const struct standard_document_unit *unit = static_cast<const struct standard_document_unit*>(sp_map_get(by_id, values->items[i]));

		if (unit && !sp_empty(unit->section))
			sp_set_add(sections, unit->section);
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
 * @param units       Vector of struct standard_document_unit *; NULL or empty
 *                    yields nothing.
 * @param word_width  Width of one word; STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH
 *                    by default.
 * @return Map of cell id to struct standard_packed_slot *, possibly empty;
 *         NULL with a pending error on failure.
 * @exception KeyError when the table, a row or a cell lacks a required key.
 */

struct sp_map *standard_semantic_packed_slots_for(const sp_val *candidate, const sp_val *table,
						  const struct sp_vec *units,
						  int64_t word_width)
{
	struct sp_map *associated, *found = sp_map_new();
	struct sp_set *cited;
	struct sp_strv *sections;
	sp_val *associations = spv_dict();
	const char *cell_id;
	void *value;
	size_t i;

	if (!units || !units->len)
		return found;

	if (!word_width)
		word_width = STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH;

	associated = standard_word_association_associate_words(table);

	if (!associated)
		return NULL;

	SP_MAP_FOREACH(associated, cell_id, value)
		spv_set(associations, cell_id,
			((const struct standard_word_association *)value)->word_index);

	cited = cited_sources(table);

	if (!cited)
		return NULL;

	sections = sp_set_sorted(cited_sections(cited, units));

	for (i = 0; i < sections->len; i++) {
		sp_val *refusals = NULL;
		struct sp_map *projected = standard_subfield_assignment_packed_slot_projection(
			candidate, table, units, associations, sections->items[i], word_width,
			&refusals);

		if (!projected)
			return NULL;

		SP_MAP_FOREACH(projected, cell_id, value) {
			const struct standard_packed_slot *slot = static_cast<const struct standard_packed_slot*>(value);
			const struct standard_packed_slot *previous = static_cast<const struct standard_packed_slot*>(sp_map_get(found, cell_id));

			/* Two applicable sections place the same quantity differently. */

			if (previous && (previous->msb != slot->msb || previous->lsb != slot->lsb))
				return sp_map_new();

			if (!previous)
				sp_map_set(found, cell_id, value);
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
 * @param units       Vector of struct standard_document_unit *; NULL or empty
 *                    yields nothing.
 * @param layout      Layout artifact (dict) the page's words are read from;
 *                    NULL when there is none.
 * @param word_width  Width of one word; STANDARD_SEMANTIC_DEFAULT_WORD_WIDTH
 *                    by default.
 * @return Map of target cell id to struct standard_normative_range_link *,
 *         possibly empty; NULL with a pending error on failure.
 */

struct sp_map *
standard_semantic_normative_links_for(const struct standard_bitfield_candidate *candidate,
				      const struct standard_table_candidate *table,
				      const struct sp_vec *units, const sp_val *layout,
				      int64_t word_width)
{
	struct sp_map *found = sp_map_new(), *associations;
	struct sp_vec *pairs, *targets, *linked, *refused = NULL;
	struct sp_set *paired, *cited;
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

	payload = standard_bitfield_candidate_to_val(candidate);
	table_payload = standard_table_candidate_to_val(table);
	words = standard_word_association_page_words(layout, candidate->page);

	/*
	 * A label a proven word pair already positions is not waiting for a
	 * rule to position it: a rule and a projection must not claim the same
	 * cell.
	 */

	pairs = standard_value_pair_value_local_pairs(payload, table_payload, word_width, &refusals);

	if (!pairs)
		return NULL;

	paired = sp_set_new();

	for (i = 0; i < pairs->len; i++) {
		struct sp_strv *cell_ids = standard_value_pair_cell_ids(static_cast<const struct standard_value_pair*>(pairs->items[i]));

		for (j = 0; j < cell_ids->len; j++)
			sp_set_add(paired, cell_ids->items[j]);
	}

	orphans = standard_word_association_unpositioned_labels(payload, table_payload, words);

	if (!orphans)
		return NULL;

	targets = sp_vec_new();
	associations = NULL;

	SPV_LIST_FOREACH(orphans, cell) {
		struct prose_field_target *target;
		sp_val *source;

		if (sp_set_has(paired, text_of(spv_get(cell, "cell_id"))))
			continue;

		if (!associations) {
			associations = standard_word_association_associate_words(table_payload);

			if (!associations)
				return NULL;
		}

		if (!spv_has(cell, "provenance"))
			return static_cast<struct sp_map*>(sp_raise(&KeyError, "'provenance'"));

		target = prose_field_target_new();
		target->cell_id = text_of(spv_get(cell, "cell_id"));
		target->label = sp_strip(text_of(spv_get(cell, "text")));
		target->word_index = association_of(associations, target->cell_id)->word_index;
		target->source_ids = sp_strv_new();

		SPV_LIST_FOREACH(spv_get(cell, "source_ids"), source)
			sp_strv_push(target->source_ids, text_of(source));

		target->provenance = text_of(spv_get(cell, "provenance"));
		sp_vec_push(targets, target);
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

	numbers = static_cast<int64_t*>(sp_alloc_atomic(sizeof(int64_t) * (targets->len + sp_map_len(associations) + 1)));

	for (i = 0; i < targets->len; i++) {
		const struct prose_field_target *target = static_cast<const struct prose_field_target*>(targets->items[i]);

		if (target->word_index)
			insert_distinct(numbers, &count, spv_as_int(target->word_index, 0));
	}

	SP_MAP_FOREACH(associations, cell_id, value) {
		const struct standard_word_association *association = static_cast<const struct standard_word_association*>(value);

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
		struct standard_normative_range_link *item = static_cast<struct standard_normative_range_link*>(linked->items[i]);

		sp_map_set(found, item->target_cell_id, item);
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
 * @param approvals              Candidate id to struct standard_bitfield_approval *.
 * @param standard_id            Identifier of the standard.
 * @param revision               Revision of the standard.
 * @param corpus_fingerprint     Fingerprint of the current corpus.
 * @param layout_fingerprint     Fingerprint of the current layout.
 * @param structure_fingerprint  Fingerprint of the current structures.
 * @param layout                 Layout artifact (dict); NULL when there is none.
 * @param units                  Vector of struct standard_document_unit *;
 *                               NULL reads as empty.
 * @return The semantic set; NULL with a pending error on failure.
 */

struct standard_semantic_set *
standard_semantic_build_semantics(const struct standard_structure_set *structures,
				  const struct sp_map *approvals, const char *standard_id,
				  const char *revision, const char *corpus_fingerprint,
				  const char *layout_fingerprint, const char *structure_fingerprint,
				  const sp_val *layout, const struct sp_vec *units)
{
	struct standard_semantic_set *set = standard_semantic_set_new();
	struct sp_map *tables = sp_map_new(), *grouped = sp_map_new();
	struct sp_strv *identities;
	size_t i, j, k;

	for (i = 0; i < structures->tables->len; i++) {
		struct standard_table_candidate *table = static_cast<struct standard_table_candidate*>(structures->tables->items[i]);

		sp_map_set(tables, table->table_id, table);
	}

	for (i = 0; i < structures->bitfields->len; i++) {
		const struct standard_bitfield_candidate *candidate = static_cast<const struct standard_bitfield_candidate*>(structures->bitfields->items[i]);
		const struct standard_table_candidate *table = static_cast<const struct standard_table_candidate*>(sp_map_get(tables, candidate->table_id));
		struct standard_semantic_promote_bitfield_opts opts = { 0 };
		struct standard_bitfield_definition *definition;
		struct sp_map *prose_links, *packed_slots;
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
			standard_bitfield_candidate_to_val(candidate),
			standard_table_candidate_to_val(table), units, 0);

		if (!packed_slots)
			return NULL;

		opts.words = standard_word_association_page_words(layout, candidate->page);
		opts.prose_links = prose_links;
		opts.packed_slots = packed_slots;
		definition = standard_semantic_promote_bitfield(
			candidate, table, static_cast<const struct standard_bitfield_approval*>(sp_map_get(approvals, candidate->bitfield_id)), standard_id,
			revision, corpus_fingerprint, layout_fingerprint, structure_fingerprint, &opts,
			&reason);

		if (definition)
			sp_vec_push(set->bitfields, definition);
		else if (reason)
			spv_append(set->blocked, reason);
		else
			return NULL;
	}

	for (i = 0; i < set->bitfields->len; i++) {
		struct standard_bitfield_definition *definition = static_cast<struct standard_bitfield_definition*>(set->bitfields->items[i]);
		const struct standard_bitfield_approval *approval =
			static_cast<const struct standard_bitfield_approval*>(sp_map_get(approvals, definition->source_bitfield_candidate_id));

		if (!sp_empty(approval->packet_identity)) {
			struct sp_vec *members = static_cast<struct sp_vec*>(sp_map_get(grouped, approval->packet_identity));

			if (!members) {
				members = sp_vec_new();
				sp_map_set(grouped, approval->packet_identity, members);
			}

			sp_vec_push(members, definition);
		}
	}

	identities = sp_strv_sorted(sp_map_keys(grouped));

	for (i = 0; i < identities->len; i++) {
		const char *identity = identities->items[i];
		struct sp_vec *members = static_cast<struct sp_vec*>(sp_map_get(grouped, identity));
		const struct standard_bitfield_definition *first = static_cast<const struct standard_bitfield_definition*>(members->items[0]);
		const struct standard_bitfield_approval *approval =
			static_cast<const struct standard_bitfield_approval*>(sp_map_get(approvals, first->source_bitfield_candidate_id));
		struct standard_packet_definition *packet = standard_packet_definition_new();
		struct sp_strv *supporting = sp_strv_new();
		sp_val *ids = spv_list();
		char *fingerprint;

		for (j = 0; j < members->len; j++) {
			const struct standard_bitfield_definition *member = static_cast<const struct standard_bitfield_definition*>(members->items[j]);

			spv_append(ids, spv_str(member->definition_id));
			sp_strv_push(packet->bitfield_definition_ids, member->definition_id);

			for (k = 0; k < member->supporting_source_ids->len; k++)
				sp_strv_push(supporting, member->supporting_source_ids->items[k]);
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
		sp_vec_push(set->packets, packet);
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

static bool strv_subset(const struct sp_strv *items, const struct sp_set *set)
{
	size_t i;

	for (i = 0; i < items->len; i++) {
		if (!sp_set_has(set, items->items[i]))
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

int standard_semantic_validate_semantics(const struct standard_semantic_set *semantics,
					 const struct standard_structure_set *structures,
					 const struct sp_set *source_ids,
					 const char *corpus_fingerprint,
					 const char *layout_fingerprint,
					 const char *structure_fingerprint)
{
	struct sp_set *candidates = sp_set_new(), *known = sp_set_new();
	size_t i, j;

	for (i = 0; i < structures->bitfields->len; i++)
		sp_set_add(candidates, ((const struct standard_bitfield_candidate *)
						structures->bitfields->items[i])->bitfield_id);

	for (i = 0; i < semantics->bitfields->len; i++)
		sp_set_add(known, ((const struct standard_bitfield_definition *)
					   semantics->bitfields->items[i])->definition_id);

	for (i = 0; i < semantics->bitfields->len; i++) {
		const struct standard_bitfield_definition *definition = static_cast<const struct standard_bitfield_definition*>(semantics->bitfields->items[i]);
		struct sp_map *seen = sp_map_new();

		if (!sp_streq(definition->corpus_fingerprint, corpus_fingerprint))
			return SP_RAISE_INT(&StandardSemanticError,
					    "definition pins a stale corpus fingerprint");

		if (!sp_streq(definition->layout_fingerprint, layout_fingerprint))
			return SP_RAISE_INT(&StandardSemanticError,
					    "definition pins a stale layout fingerprint");

		if (!sp_streq(definition->structure_fingerprint, structure_fingerprint))
			return SP_RAISE_INT(&StandardSemanticError,
					    "definition pins a stale structure fingerprint");

		if (!sp_set_has(candidates, definition->source_bitfield_candidate_id))
			return SP_RAISE_INT(&StandardSemanticError,
					    "definition names an unknown candidate");

		if (definition->bit_order == BIT_ORDER_UNKNOWN)
			return SP_RAISE_INT(&StandardSemanticError, "definition has no bit order");

		if (sp_re_match(standard_semantic_assistant_identity(),
				sp_strip(sp_or(definition->approved_by, ""))))
			return SP_RAISE_INT(&StandardSemanticError,
					    "definition was approved by an assistant");

		for (j = 0; j < definition->fields->len; j++) {
			const struct standard_field_definition *field = static_cast<const struct standard_field_definition*>(definition->fields->items[j]);
			int64_t span = field->msb - field->lsb;
			sp_val *bounds = int_range(field->lsb, field->msb + 1);
			struct sp_set *occupied;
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

			if (sp_strv_contains(field->provenance_grades,
					     provenance_quality_str(PROVENANCE_QUALITY_UNRESOLVED)))
				return SP_RAISE_INT(&StandardSemanticError,
						    "field rests on unresolved provenance");

			if (field->word_association_source == ASSOCIATION_SOURCE_UNKNOWN)
				return SP_RAISE_INT(&StandardSemanticError,
						    "field belongs to no resolvable word");

			key = word_key(field->word_index, field->word_label);
			occupied = static_cast<struct sp_set*>(sp_map_get(seen, key));

			if (!occupied) {
				occupied = sp_set_new();
				sp_map_set(seen, key, occupied);
			}

			if (meets_bits(occupied, field->lsb, field->msb))
				return SP_RAISE_INT(&StandardSemanticError,
						    "fields overlap within a word");

			add_bits(occupied, field->lsb, field->msb);
		}
	}

	for (i = 0; i < semantics->packets->len; i++) {
		const struct standard_packet_definition *packet = static_cast<const struct standard_packet_definition*>(semantics->packets->items[i]);

		if (!strv_subset(packet->bitfield_definition_ids, known))
			return SP_RAISE_INT(&StandardSemanticError,
					    "packet names an unknown definition");

		if (!strv_subset(packet->supporting_source_ids, source_ids))
			return SP_RAISE_INT(&StandardSemanticError,
					    "packet cites an unknown canonical source");
	}

	return 0;
}
