/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Schema-versioned identities for local canonical technical standards: the
 * records, their validation and the canonical serialization behind every
 * fingerprint.
 */

#include <stddef.h>

#include <client/standard/standard_schema.h>

#include <common/sp_hash.h>
#include <common/sp_re.h>

SP_EXC_DEFINE(StandardSchemaError, ValueError);

const int64_t standard_schema_supported_unit_schema_versions[3] = { 1, 2, 3 };
const int64_t standard_schema_supported_corpus_schema_versions[3] = { 1, 2, 3 };
const char *const standard_schema_vector_index_formats[2] = {
	"canonical-json-float-v1", "float32-npy-v1",
};

#define SHA256_RE "^[0-9a-f]{64}$"
#define SOURCE_ID_RE "^std-[0-9a-f]{32}$"

static const char *const content_type_names[] = {
	"REQUIREMENT", "RECOMMENDATION", "DEFINITION", "INFORMATIVE", "EXAMPLE", "TABLE",
	"FIGURE", "FORMULA", "FRONT_MATTER", "PAGE_FURNITURE", "UNKNOWN",
};

static const char *const layout_kind_names[] = {
	"PROSE", "HEADING", "COLUMNAR", "FURNITURE", "TOC_ENTRY",
};

static const char *const modality_names[] = {
	"SHALL", "SHOULD", "MAY", "MUST", "NONE", "UNKNOWN",
};

static const char *const validation_status_names[] = {
	"NOT_REVIEWED", "PARTIALLY_REVIEWED", "APPROVED", "REJECTED",
};

/**
 * @brief Looks a name up in a table of enum names.
 *
 * @param names  The names, indexed by enum value.
 * @param n      Number of names.
 * @param text   Name to find; NULL matches nothing.
 * @return The index, or -1.
 */

static int name_index(const char *const *names, size_t n, const char *text)
{
	if (!text)
		return -1;

	for (size_t i = 0; i < n; i++) {
		if (strcmp(names[i], text) == 0)
			return (int)i;
	}

	return -1;
}

/**
 * @brief Gives the stored name of a content type.
 *
 * @param value  Content type.
 * @return Its name, e.g. "REQUIREMENT".
 */

const char *standard_content_type_str(enum standard_content_type value)
{
	return content_type_names[value];
}

/**
 * @brief Reads a content type from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the content type.
 * @return false when the name is not a content type.
 */

bool standard_content_type_parse(const char *text, enum standard_content_type *out)
{
	int i = name_index(content_type_names, SP_ARRAY_LEN(content_type_names), text);

	if (i < 0)
		return false;

	*out = (enum standard_content_type)i;

	return true;
}

/**
 * @brief Gives the stored name of a layout kind.
 *
 * @param value  Layout kind.
 * @return Its name, e.g. "PROSE".
 */

const char *standard_layout_kind_str(enum standard_layout_kind value)
{
	return layout_kind_names[value];
}

/**
 * @brief Reads a layout kind from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the layout kind.
 * @return false when the name is not a layout kind.
 */

bool standard_layout_kind_parse(const char *text, enum standard_layout_kind *out)
{
	int i = name_index(layout_kind_names, SP_ARRAY_LEN(layout_kind_names), text);

	if (i < 0)
		return false;

	*out = (enum standard_layout_kind)i;

	return true;
}

/**
 * @brief Gives the stored name of a modality.
 *
 * @param value  Modality.
 * @return Its name, e.g. "SHALL".
 */

const char *standard_modality_str(enum standard_modality value)
{
	return modality_names[value];
}

/**
 * @brief Reads a modality from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the modality.
 * @return false when the name is not a modality.
 */

bool standard_modality_parse(const char *text, enum standard_modality *out)
{
	int i = name_index(modality_names, SP_ARRAY_LEN(modality_names), text);

	if (i < 0)
		return false;

	*out = (enum standard_modality)i;

	return true;
}

/**
 * @brief Gives the stored name of a validation status.
 *
 * @param value  Validation status.
 * @return Its name, e.g. "NOT_REVIEWED".
 */

const char *human_validation_status_str(enum human_validation_status value)
{
	return validation_status_names[value];
}

/**
 * @brief Reads a validation status from its stored name.
 *
 * @param text  Name to read; NULL matches nothing.
 * @param out   Receives the validation status.
 * @return false when the name is not a validation status.
 */

bool human_validation_status_parse(const char *text, enum human_validation_status *out)
{
	int i = name_index(validation_status_names, SP_ARRAY_LEN(validation_status_names), text);

	if (i < 0)
		return false;

	*out = (enum human_validation_status)i;

	return true;
}

/**
 * @brief Builds the default retrieval configuration recorded with a binding.
 *
 * @return A fresh dict (version, fusion, rrf_constant, candidate counts,
 *         final_top_k, neighbor_context_size, cross_reference_expansion_limit).
 */

sp_val *standard_schema_default_standard_retrieval_configuration(void)
{
	return spv_dict_of("version", spv_str("standard-retrieval-policy-v1"),
			   "fusion", spv_str("rrf-v1"),
			   "rrf_constant", spv_int(60),
			   "lexical_candidate_count", spv_int(20),
			   "vector_candidate_count", spv_int(20),
			   "final_top_k", spv_int(5),
			   "neighbor_context_size", spv_int(1),
			   "cross_reference_expansion_limit", spv_int(2), NULL);
}

/**
 * @brief Serializes a value the one way every fingerprint is taken over.
 *
 * Sorted keys, compact separators and unescaped UTF-8 make the bytes depend
 * on the value alone, so a hash of them identifies content rather than a
 * particular dump.
 *
 * @param value  Value to serialize.
 * @return The UTF-8 bytes, followed by a NUL that len does not count; data is
 *         NULL with a pending error on failure.
 * @exception ValueError when the value holds a NaN or an infinity.
 */

struct sp_bytes standard_schema_canonical_json(const sp_val *value)
{
	struct sp_bytes out = { NULL, 0 };
	char *text = sp_json_dumps_ex(value, SP_JSON_UNICODE | SP_JSON_SORT_KEYS |
					     SP_JSON_COMPACT | SP_JSON_NO_NAN, -1);

	if (!text)
		return out;

	out.data = (const uint8_t *)text;
	out.len = strlen(text);

	return out;
}

/**
 * @brief Hashes the canonical serialization of a value.
 *
 * @param value  Value to fingerprint.
 * @return 64 lowercase hex digits; NULL with a pending error on failure.
 * @exception ValueError when the value holds a NaN or an infinity.
 */

char *standard_schema_sha256_json(const sp_val *value)
{
	struct sp_bytes bytes = standard_schema_canonical_json(value);

	if (!bytes.data)
		return NULL;

	return sp_sha256_hex_bytes(bytes.data, bytes.len);
}

/**
 * @brief Hashes the text of a canonical unit.
 *
 * @param text  Unit text.
 * @return 64 lowercase hex digits.
 */

char *standard_schema_source_content_sha256(const char *text)
{
	return sp_sha256_hex(text);
}

/**
 * @brief Builds an index-independent unit identity that includes the text.
 *
 * A re-extraction that changes what a unit says produces a different id.
 * Position is included as well, so two units with identical text on one page
 * stay distinguishable.
 *
 * @param standard_id    Standard the unit belongs to.
 * @param revision       Revision of that standard.
 * @param page           Page the unit sits on.
 * @param section        Clause number, NULL when the unit has none.
 * @param unit_position  Position of the unit in reading order.
 * @param text           Canonical text of the unit.
 * @return "std-" followed by 32 lowercase hex digits.
 */

char *standard_schema_make_source_id(const char *standard_id, const char *revision,
				     int64_t page, const char *section,
				     int64_t unit_position, const char *text)
{
	sp_val *identity = spv_dict_of(
		"standard_id", spv_str(standard_id),
		"revision", spv_str(revision),
		"page", spv_int(page),
		"section", section ? spv_str(section) : NULL,
		"unit_position", spv_int(unit_position),
		"source_content_sha256", spv_str(standard_schema_source_content_sha256(text)),
		NULL);
	char *hash = standard_schema_sha256_json(identity);

	if (!hash)
		return NULL;

	return sp_cat("std-", sp_slice(hash, 0, 32), NULL);
}

/**
 * @brief Checks that a value is a lowercase SHA-256 in hex.
 *
 * @param value  Value to check; NULL fails.
 * @param name   Field name, for the message.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError "<name> must be a lowercase SHA-256".
 */

static int require_sha(const char *value, const char *name)
{
	if (!value || !sp_re_fullmatch_p(SHA256_RE, 0, value))
		return SP_RAISE_INT(&StandardSchemaError, "%s must be a lowercase SHA-256", name);

	return 0;
}

/**
 * @brief Checks a SHA-256 that may be absent.
 *
 * @param value  Value to check; NULL passes.
 * @param name   Field name, for the message.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError "<name> must be a lowercase SHA-256".
 */

static int require_optional_sha(const char *value, const char *name)
{
	if (value)
		return require_sha(value, name);

	return 0;
}

/**
 * @brief Tells whether a text is a well-formed source id.
 *
 * @param value  Text to test; NULL fails.
 * @return true for "std-" followed by 32 lowercase hex digits.
 */

static bool is_source_id(const char *value)
{
	return value && sp_re_fullmatch_p(SOURCE_ID_RE, 0, value);
}

/**
 * @brief Tells whether a version is one of a list of supported ones.
 *
 * @param versions  Supported versions.
 * @param n         Number of versions.
 * @param version   Version to look up.
 * @return true when it is supported.
 */

static bool version_in(const int64_t *versions, size_t n, int64_t version)
{
	for (size_t i = 0; i < n; i++) {
		if (versions[i] == version)
			return true;
	}

	return false;
}

/*
 * Reading a record from a dict: the keys are checked against the record's
 * fields the way a constructor binds keyword arguments, then each plain field
 * is converted. Fields with their own representation are read by the caller.
 */

/** How a field is stored in its struct. */

enum field_kind {
	F_STR,		/**< const char *, None reads as NULL */
	F_INT,		/**< int64_t */
	F_BOOL,		/**< bool */
	F_STRV,		/**< struct sp_strv * */
	F_SPECIAL,	/**< read by the caller */
};

/** One field of a record. */

struct field_spec {
	const char *name;
	enum field_kind kind;
	bool required;	/**< no default value */
	size_t offset;	/**< position of the member in the struct */
};

/**
 * @brief Tells whether a name is one of the fields of a record.
 *
 * @param specs  Fields of the record.
 * @param n      Number of fields.
 * @param name   Name to look up.
 * @return true when it is.
 */

static bool has_field(const struct field_spec *specs, size_t n, const char *name)
{
	for (size_t i = 0; i < n; i++) {
		if (strcmp(specs[i].name, name) == 0)
			return true;
	}

	return false;
}

/**
 * @brief Converts a value to an integer the way int() does.
 *
 * @param value  Value to convert.
 * @param out    Receives the integer.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when a string is not an integer literal.
 * @exception TypeError when the value is None or not a number or a string.
 */

static int to_int(const sp_val *value, int64_t *out)
{
	switch (spv_kind(value)) {
	case SPV_BOOL:
	case SPV_INT:
	case SPV_FLOAT:
		*out = spv_as_int(value, 0);
		return 0;
	case SPV_STR: {
		char *text = sp_replace(sp_strip(spv_as_str(value)), "_", "");

		if (!sp_parse_int(text, out))
			return SP_RAISE_INT(&ValueError,
					    "invalid literal for int() with base 10: %s",
					    sp_repr(spv_as_str(value)));

		return 0;
	}
	default:
		return SP_RAISE_INT(&TypeError, "int() argument must be a string, a bytes-like "
				    "object or a real number, not '%s'",
				    value ? "object" : "NoneType");
	}
}

/**
 * @brief Binds a dict of keyword values to the fields of a record.
 *
 * An unknown key fails first, then the required fields that are absent, in
 * declaration order; then every plain field present is converted and stored.
 *
 * @param cls    Name of the record, for the messages.
 * @param specs  Fields of the record.
 * @param n      Number of fields.
 * @param kw     The keyword values, a dict.
 * @param obj    Struct receiving the plain fields.
 * @return 0, or -1 with a pending error.
 * @exception TypeError on an unknown key, a missing field or a value of the
 *            wrong type.
 */

static int bind_fields(const char *cls, const struct field_spec *specs, size_t n,
		       const sp_val *kw, void *obj)
{
	const char *key;
	sp_val *value;
	struct sp_strv *missing = sp_strv_new();

	if (!spv_is_dict(kw))
		return SP_RAISE_INT(&TypeError, "%s() argument after ** must be a mapping", cls);

	SPV_DICT_FOREACH(kw, key, value) {
		if (!has_field(specs, n, key))
			return SP_RAISE_INT(&TypeError,
					    "%s.__init__() got an unexpected keyword argument '%s'",
					    cls, key);
	}

	for (size_t i = 0; i < n; i++) {
		if (specs[i].required && !spv_has(kw, specs[i].name))
			sp_strv_push(missing, sp_fmt("'%s'", specs[i].name));
	}

	if (missing->len > 0) {
		char *names;

		if (missing->len == 1) {
			names = (char *)missing->items[0];
		} else if (missing->len == 2) {
			names = sp_fmt("%s and %s", missing->items[0], missing->items[1]);
		} else {
			struct sp_strv *head = sp_strv_slice(missing, 0, (int64_t)missing->len - 1);

			names = sp_fmt("%s, and %s", sp_join(", ", head),
				       missing->items[missing->len - 1]);
		}

		return SP_RAISE_INT(&TypeError, "%s.__init__() missing %zu required positional "
				    "argument%s: %s", cls, missing->len,
				    missing->len == 1 ? "" : "s", names);
	}

	for (size_t i = 0; i < n; i++) {
		char *slot = (char *)obj + specs[i].offset;

		if (specs[i].kind == F_SPECIAL || !spv_has(kw, specs[i].name))
			continue;

		value = spv_get(kw, specs[i].name);
		switch (specs[i].kind) {
		case F_STR:
			if (value && !spv_is_str(value))
				return SP_RAISE_INT(&TypeError, "%s.%s must be a string, not %s",
						    cls, specs[i].name, spv_repr(value));
			*(const char **)slot = value ? spv_as_str(value) : NULL;
			break;
		case F_INT:
			if (!spv_is_number(value) && !spv_is_bool(value))
				return SP_RAISE_INT(&TypeError, "%s.%s must be an integer, not %s",
						    cls, specs[i].name, spv_repr(value));
			*(int64_t *)slot = spv_as_int(value, 0);
			break;
		case F_BOOL:
			if (!spv_is_bool(value) && !spv_is_number(value))
				return SP_RAISE_INT(&TypeError, "%s.%s must be a boolean, not %s",
						    cls, specs[i].name, spv_repr(value));
			*(bool *)slot = spv_truthy(value);
			break;
		case F_STRV: {
			sp_val *item;
			struct sp_strv *items = sp_strv_new();

			if (!spv_is_list(value))
				return SP_RAISE_INT(&TypeError, "%s.%s must be a list, not %s",
						    cls, specs[i].name, spv_repr(value));
			SPV_LIST_FOREACH(value, item) {
				if (!spv_is_str(item))
					return SP_RAISE_INT(&TypeError,
							    "%s.%s must hold strings, not %s", cls,
							    specs[i].name, spv_repr(item));
				sp_strv_push(items, spv_as_str(item));
			}
			*(struct sp_strv **)slot = items;
			break;
		}
		case F_SPECIAL:
			break;
		}
	}

	return 0;
}

/**
 * @brief Turns a pending construction error into a malformed-record error.
 *
 * KeyError, TypeError and ValueError (StandardSchemaError included) become a
 * StandardSchemaError "<what>: <message>"; any other error stays pending.
 *
 * @param what  Prefix of the message, e.g. "malformed source unit".
 * @return NULL, with the error pending.
 */

static void *malformed(const char *what)
{
	if (sp_err_is(&KeyError) || sp_err_is(&TypeError) || sp_err_is(&ValueError)) {
		char *message = sp_strdup(sp_err_msg());

		sp_err_clear();
		sp_raise(&StandardSchemaError, "%s: %s", what, message);
	}

	return NULL;
}

/**
 * @brief Reads an enum member from a stored value, by its name.
 *
 * @param value   Stored value.
 * @param cls     Name of the enum, for the message.
 * @param names   Member names, indexed by value.
 * @param n       Number of members.
 * @param out     Receives the member's index.
 * @return 0, or -1 with a pending error.
 * @exception ValueError "<repr> is not a valid <cls>".
 */

static int parse_enum(const sp_val *value, const char *cls, const char *const *names,
		      size_t n, int *out)
{
	int i = spv_is_str(value) ? name_index(names, n, spv_as_str(value)) : -1;

	if (i < 0)
		return SP_RAISE_INT(&ValueError, "%s is not a valid %s", spv_repr(value), cls);

	*out = i;

	return 0;
}

/**
 * @brief Reads an optional bbox: a falsy value is absent, else four numbers.
 *
 * @param value    Stored value.
 * @param message  Message when the bbox does not hold four numbers.
 * @param out      Receives the four numbers, or NULL.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when an item is not a number.
 * @exception TypeError when the value is not a list.
 * @exception StandardSchemaError when it does not hold four items.
 */

static int read_bbox(const sp_val *value, const char *message, const double **out)
{
	double *box;
	size_t n;
	sp_val *item;
	size_t i = 0;

	*out = NULL;
	if (!spv_truthy(value))
		return 0;

	if (!spv_is_list(value))
		return SP_RAISE_INT(&TypeError, "'%s' object is not iterable",
				    spv_is_number(value) ? "int" : "object");

	n = spv_len(value);
	box = SP_NEW_N(double, n ? n : 1);
	SPV_LIST_FOREACH(value, item) {
		double f;

		if (spv_is_bool(item) || spv_is_number(item)) {
			f = spv_as_float(item, 0.0);
		} else if (spv_is_str(item) && sp_parse_float(sp_strip(spv_as_str(item)), &f)) {
			/* a numeric string converts, as float() does */
		} else if (spv_is_str(item)) {
			return SP_RAISE_INT(&ValueError, "could not convert string to float: %s",
					    sp_repr(spv_as_str(item)));
		} else {
			return SP_RAISE_INT(&TypeError, "float() argument must be a string or a "
					    "real number, not %s", spv_repr(item));
		}
		box[i++] = f;
	}

	if (n != 4)
		return SP_RAISE_INT(&StandardSchemaError, "%s", message);

	*out = box;

	return 0;
}

/**
 * @brief Serializes an optional bbox.
 *
 * @param bbox  Four numbers, or NULL.
 * @return A list of four floats, or NULL for None.
 */

static sp_val *bbox_val(const double *bbox)
{
	if (!bbox)
		return NULL;

	return spv_list_of(4, spv_float(bbox[0]), spv_float(bbox[1]), spv_float(bbox[2]),
			   spv_float(bbox[3]));
}

/**
 * @brief Gives the value under a key, or a default when the key is absent.
 *
 * @param d     Dict.
 * @param key   Key.
 * @param dflt  Default.
 * @return The value or the default.
 */

static sp_val *get_or(const sp_val *d, const char *key, sp_val *dflt)
{
	return spv_has(d, key) ? spv_get(d, key) : dflt;
}

/* StandardBinding */

#define B(f, k, r) { #f, k, r, offsetof(struct standard_binding, f) }

static const struct field_spec binding_fields[] = {
	B(standard_id, F_STR, true),
	B(revision, F_STR, true),
	B(pdf_sha256, F_STR, true),
	B(corpus_manifest_sha256, F_STR, true),
	B(index_fingerprint, F_STR, true),
	B(extractor_version, F_STR, true),
	B(corpus_schema_version, F_INT, false),
	B(bound_at, F_STR, false),
	B(data_origin, F_STR, false),
	B(vector_index_fingerprint, F_STR, false),
	B(cross_reference_index_fingerprint, F_STR, false),
	B(retrieval_fingerprint, F_STR, false),
};

#undef B

/**
 * @brief Allocates a binding holding the defaults.
 *
 * @return The binding; its required fields are NULL until the caller sets them.
 */

struct standard_binding *standard_binding_new(void)
{
	struct standard_binding *self = SP_NEW(struct standard_binding);

	self->corpus_schema_version = STANDARD_SCHEMA_STANDARD_SCHEMA_VERSION;
	self->data_origin = "LICENSED_STANDARD";

	return self;
}

/**
 * @brief Validates a binding once its fields are set.
 *
 * @param self  Binding to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when a fingerprint is not a lowercase
 *            SHA-256, an identifier is empty or the corpus schema is unknown.
 */

int standard_binding_post_init(const struct standard_binding *self)
{
	if (require_sha(self->pdf_sha256, "pdf_sha256") < 0 ||
	    require_sha(self->corpus_manifest_sha256, "corpus_manifest_sha256") < 0 ||
	    require_sha(self->index_fingerprint, "index_fingerprint") < 0)
		return -1;

	if (require_optional_sha(self->vector_index_fingerprint, "vector_index_fingerprint") < 0 ||
	    require_optional_sha(self->cross_reference_index_fingerprint,
				 "cross_reference_index_fingerprint") < 0 ||
	    require_optional_sha(self->retrieval_fingerprint, "retrieval_fingerprint") < 0)
		return -1;

	if (sp_empty(self->standard_id) || sp_empty(self->revision) ||
	    sp_empty(self->extractor_version))
		return SP_RAISE_INT(&StandardSchemaError, "binding identifiers must not be empty");

	if (!version_in(standard_schema_supported_corpus_schema_versions, 3,
			self->corpus_schema_version))
		return SP_RAISE_INT(&StandardSchemaError, "unsupported corpus schema version");

	return 0;
}

/**
 * @brief Wraps an optional string as a value.
 *
 * @param s  String, or NULL.
 * @return A string value, or NULL for None.
 */

static sp_val *opt_str(const char *s)
{
	return s ? spv_str(s) : NULL;
}

/**
 * @brief Serializes a binding, fields in declaration order.
 *
 * @param self  Binding to serialize.
 * @return A dict with one key per field.
 */

sp_val *standard_binding_to_val(const struct standard_binding *self)
{
	return spv_dict_of(
		"standard_id", opt_str(self->standard_id),
		"revision", opt_str(self->revision),
		"pdf_sha256", opt_str(self->pdf_sha256),
		"corpus_manifest_sha256", opt_str(self->corpus_manifest_sha256),
		"index_fingerprint", opt_str(self->index_fingerprint),
		"extractor_version", opt_str(self->extractor_version),
		"corpus_schema_version", spv_int(self->corpus_schema_version),
		"bound_at", opt_str(self->bound_at),
		"data_origin", opt_str(self->data_origin),
		"vector_index_fingerprint", opt_str(self->vector_index_fingerprint),
		"cross_reference_index_fingerprint",
		opt_str(self->cross_reference_index_fingerprint),
		"retrieval_fingerprint", opt_str(self->retrieval_fingerprint), NULL);
}

/**
 * @brief Reads and validates a binding; keys that are not fields are ignored.
 *
 * @param raw  Dict to read.
 * @return The binding; NULL with a pending error on failure.
 * @exception StandardSchemaError "malformed standard binding: ..." when a
 *            required field is missing, mistyped or invalid.
 */

struct standard_binding *standard_binding_from_val(const sp_val *raw)
{
	struct standard_binding *self = standard_binding_new();
	sp_val *kw = spv_dict();

	for (size_t i = 0; i < SP_ARRAY_LEN(binding_fields); i++) {
		if (spv_has(raw, binding_fields[i].name))
			spv_set(kw, binding_fields[i].name, spv_get(raw, binding_fields[i].name));
	}

	if (bind_fields("StandardBinding", binding_fields, SP_ARRAY_LEN(binding_fields), kw,
			self) < 0 ||
	    standard_binding_post_init(self) < 0)
		return static_cast<struct standard_binding*>(malformed("malformed standard binding"));

	return self;
}

/* StandardTableCell */

#define C(f, k, r) { #f, k, r, offsetof(struct standard_schema_standard_table_cell, f) }

static const struct field_spec table_cell_fields[] = {
	C(column_index, F_INT, true),
	C(text, F_STR, true),
	C(column, F_STR, false),
	C(span_ids, F_STRV, false),
	C(bbox, F_SPECIAL, false),
};

#undef C

/**
 * @brief Allocates a table cell holding the defaults.
 *
 * @return The cell; column_index is 0 and text NULL until the caller sets them.
 */

struct standard_schema_standard_table_cell *standard_schema_standard_table_cell_new(void)
{
	struct standard_schema_standard_table_cell *self =
		SP_NEW(struct standard_schema_standard_table_cell);

	self->column = "";
	self->span_ids = sp_strv_new();

	return self;
}

/**
 * @brief Validates a table cell once its fields are set.
 *
 * @param self  Cell to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when the column position is negative.
 */

int standard_schema_standard_table_cell_post_init(
	const struct standard_schema_standard_table_cell *self)
{
	if (self->column_index < 0)
		return SP_RAISE_INT(&StandardSchemaError, "table cell needs a column position");

	return 0;
}

/**
 * @brief Serializes a table cell, fields in declaration order.
 *
 * @param self  Cell to serialize.
 * @return A dict; span_ids and bbox are lists, an absent bbox is None.
 */

sp_val *standard_schema_standard_table_cell_to_val(
	const struct standard_schema_standard_table_cell *self)
{
	return spv_dict_of("column_index", spv_int(self->column_index),
			   "text", opt_str(self->text),
			   "column", opt_str(self->column),
			   "span_ids", spv_from_strv(self->span_ids),
			   "bbox", bbox_val(self->bbox), NULL);
}

/**
 * @brief Reads and validates a table cell.
 *
 * @param raw  Dict to read.
 * @return The cell; NULL with a pending error on failure.
 * @exception StandardSchemaError when the cell is invalid or its bbox does
 *            not hold four numbers.
 * @exception TypeError when a required field is missing or a key is unknown.
 * @exception ValueError when a bbox item is not a number.
 */

struct standard_schema_standard_table_cell *standard_schema_standard_table_cell_from_val(
	const sp_val *raw)
{
	struct standard_schema_standard_table_cell *self;
	sp_val *value, *span_ids;

	if (!spv_is_dict(raw))
		return static_cast<struct standard_schema_standard_table_cell*>(sp_raise(&TypeError, "'%s' object is not iterable",
				raw ? "object" : "NoneType"));

	self = standard_schema_standard_table_cell_new();
	value = spv_copy(raw);
	span_ids = spv_get(value, "span_ids");
	spv_set(value, "span_ids", spv_truthy(span_ids) ? span_ids : spv_list());
	if (bind_fields("StandardTableCell", table_cell_fields, SP_ARRAY_LEN(table_cell_fields),
			value, self) < 0)
		return NULL;

	if (read_bbox(spv_get(value, "bbox"), "table cell bbox needs four numbers",
		      &self->bbox) < 0)
		return NULL;

	if (standard_schema_standard_table_cell_post_init(self) < 0)
		return NULL;

	return self;
}

/* StandardTableStructure */

#define S(f, k, r) { #f, k, r, offsetof(struct standard_table_structure, f) }

static const struct field_spec table_structure_fields[] = {
	S(table_id, F_STR, true),
	S(row_index, F_INT, true),
	S(columns, F_STRV, false),
	S(cells, F_SPECIAL, false),
	S(row_key, F_STR, false),
	S(caption, F_STR, false),
	S(page, F_SPECIAL, false),
	S(bbox, F_SPECIAL, false),
	S(is_header, F_BOOL, false),
};

#undef S

/**
 * @brief Allocates a table structure holding the defaults.
 *
 * @return The structure; table_id is NULL until the caller sets it.
 */

struct standard_table_structure *standard_table_structure_new(void)
{
	struct standard_table_structure *self = SP_NEW(struct standard_table_structure);

	self->columns = sp_strv_new();
	self->cells = sp_vec_new();
	self->row_key = "";
	self->caption = "";

	return self;
}

/**
 * @brief Validates a table structure once its fields are set.
 *
 * @param self  Structure to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when the table identity is empty, the row
 *            position negative or two cells claim one column.
 */

int standard_table_structure_post_init(const struct standard_table_structure *self)
{
	struct sp_set *seen = sp_set_new();

	if (sp_empty(self->table_id))
		return SP_RAISE_INT(&StandardSchemaError, "table structure needs a table identity");

	if (self->row_index < 0)
		return SP_RAISE_INT(&StandardSchemaError, "table structure needs a row position");

	for (size_t i = 0; i < self->cells->len; i++) {
		const struct standard_schema_standard_table_cell *cell = static_cast<const struct standard_schema_standard_table_cell*>(self->cells->items[i]);

		if (!sp_set_add(seen, sp_int_str(cell->column_index)))
			return SP_RAISE_INT(&StandardSchemaError, "two cells claim one column");
	}

	return 0;
}

/**
 * @brief Names the column of a cell: the printed header, or its position.
 *
 * @param self  Structure the cell belongs to.
 * @param cell  Cell to name.
 * @return The cell's own header, else the header at its index, else "col<index>".
 */

const char *standard_table_structure_column_of(
	const struct standard_table_structure *self,
	const struct standard_schema_standard_table_cell *cell)
{
	if (!sp_empty(cell->column))
		return cell->column;

	if (cell->column_index < (int64_t)self->columns->len &&
	    !sp_empty(self->columns->items[cell->column_index]))
		return self->columns->items[cell->column_index];

	return sp_fmt("col%lld", (long long)cell->column_index);
}

/**
 * @brief Serializes a table structure.
 *
 * @param self  Structure to serialize.
 * @return A dict: table_id, row_index, columns, cells, row_key, caption, page,
 *         bbox, is_header.
 */

sp_val *standard_table_structure_to_val(const struct standard_table_structure *self)
{
	sp_val *cells = spv_list();

	for (size_t i = 0; i < self->cells->len; i++)
		spv_append(cells,
			   standard_schema_standard_table_cell_to_val(static_cast<const struct standard_schema_standard_table_cell*>(self->cells->items[i])));

	return spv_dict_of("table_id", opt_str(self->table_id),
			   "row_index", spv_int(self->row_index),
			   "columns", spv_from_strv(self->columns),
			   "cells", cells,
			   "row_key", opt_str(self->row_key),
			   "caption", opt_str(self->caption),
			   "page", self->page ? spv_copy(self->page) : NULL,
			   "bbox", bbox_val(self->bbox),
			   "is_header", spv_bool(self->is_header), NULL);
}

/**
 * @brief Reads and validates a table structure and its cells.
 *
 * @param raw  Dict to read.
 * @return The structure; NULL with a pending error on failure.
 * @exception StandardSchemaError when the structure or one of its cells is
 *            invalid, or a bbox does not hold four numbers.
 * @exception TypeError when a required field is missing or a key is unknown.
 * @exception ValueError when a bbox item is not a number.
 */

struct standard_table_structure *standard_table_structure_from_val(const sp_val *raw)
{
	struct standard_table_structure *self;
	sp_val *value, *columns, *cells, *item, *page;

	if (!spv_is_dict(raw))
		return static_cast<struct standard_table_structure*>(sp_raise(&TypeError, "'%s' object is not iterable",
				raw ? "object" : "NoneType"));

	self = standard_table_structure_new();
	value = spv_copy(raw);
	columns = spv_get(value, "columns");
	spv_set(value, "columns", spv_truthy(columns) ? columns : spv_list());
	cells = spv_get(value, "cells");
	spv_set(value, "cells", spv_truthy(cells) ? cells : spv_list());
	SPV_LIST_FOREACH(spv_get(value, "cells"), item) {
		struct standard_schema_standard_table_cell *cell =
			standard_schema_standard_table_cell_from_val(item);

		if (!cell)
			return NULL;

		sp_vec_push(self->cells, cell);
	}

	if (bind_fields("StandardTableStructure", table_structure_fields,
			SP_ARRAY_LEN(table_structure_fields), value, self) < 0)
		return NULL;

	if (read_bbox(spv_get(value, "bbox"), "table structure bbox needs four numbers",
		      &self->bbox) < 0)
		return NULL;

	page = spv_get(value, "page");
	if (page && !spv_is_int(page) && !spv_is_bool(page))
		return static_cast<struct standard_table_structure*>(sp_raise(&TypeError,
				"StandardTableStructure.page must be an integer, not %s",
				spv_repr(page)));

	self->page = page ? spv_int(spv_as_int(page, 0)) : NULL;
	if (standard_table_structure_post_init(self) < 0)
		return NULL;

	return self;
}

/* StandardDocumentUnit */

#define U(f, k, r) { #f, k, r, offsetof(struct standard_document_unit, f) }

static const struct field_spec unit_fields[] = {
	U(source_id, F_STR, true),
	U(standard_id, F_STR, true),
	U(revision, F_STR, true),
	U(section, F_STR, true),
	U(page, F_INT, true),
	U(heading_path, F_STRV, true),
	U(content_type, F_SPECIAL, true),
	U(modality, F_SPECIAL, true),
	U(text, F_STR, true),
	U(source_pdf_sha256, F_STR, true),
	U(source_content_sha256, F_STR, true),
	U(extractor_version, F_STR, true),
	U(parent_source_id, F_STR, false),
	U(cross_references, F_STRV, false),
	U(warnings, F_STRV, false),
	U(needs_review, F_BOOL, false),
	U(needs_structured_review, F_BOOL, false),
	U(schema_version, F_INT, false),
	U(layout_kind, F_SPECIAL, false),
	U(retrievable, F_BOOL, false),
	U(is_front_matter, F_BOOL, false),
	U(is_toc_entry, F_BOOL, false),
	U(possible_table_continuation, F_BOOL, false),
	U(unit_position, F_INT, false),
	U(table_structure, F_SPECIAL, false),
};

#undef U

static const char *const unit_schema_2_fields[] = {
	"layout_kind", "retrievable", "is_front_matter", "is_toc_entry",
	"possible_table_continuation", "unit_position",
};

/**
 * @brief Allocates a unit holding the defaults.
 *
 * @return The unit; its required fields are zero until the caller sets them.
 */

struct standard_document_unit *standard_document_unit_new(void)
{
	struct standard_document_unit *self = SP_NEW(struct standard_document_unit);

	self->heading_path = sp_strv_new();
	self->cross_references = sp_strv_new();
	self->warnings = sp_strv_new();
	self->schema_version = STANDARD_SCHEMA_STANDARD_UNIT_SCHEMA_VERSION;
	self->layout_kind = STANDARD_LAYOUT_KIND_PROSE;
	self->retrievable = true;

	return self;
}

/**
 * @brief Validates a unit once its fields are set.
 *
 * The recorded content hash must be a hash of this very text: a unit whose
 * content and fingerprint disagree would make the whole corpus unverifiable.
 *
 * @param self  Unit to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when an identity is malformed, the page is
 *            not positive, the text is blank, the schema version is unknown
 *            or older than the evidence the unit carries, or a hash is
 *            malformed or does not match the text.
 */

int standard_document_unit_post_init(const struct standard_document_unit *self)
{
	if (!is_source_id(self->source_id))
		return SP_RAISE_INT(&StandardSchemaError, "malformed source_id");

	if (self->parent_source_id && !is_source_id(self->parent_source_id))
		return SP_RAISE_INT(&StandardSchemaError, "malformed parent_source_id");

	if (self->page < 1 || sp_empty(sp_strip(self->text ? self->text : "")))
		return SP_RAISE_INT(&StandardSchemaError,
				    "source unit needs a positive page and text");

	if (!version_in(standard_schema_supported_unit_schema_versions, 3, self->schema_version))
		return SP_RAISE_INT(&StandardSchemaError, "unsupported source unit schema");

	/*
	 * A v1 unit predates layout evidence, so carrying any non-default layout
	 * field means the version and the content disagree.
	 */

	if (self->schema_version < 3 && self->table_structure)
		return SP_RAISE_INT(&StandardSchemaError,
				    "table structure needs source unit schema 3");

	if (self->schema_version < 2 &&
	    (self->layout_kind != STANDARD_LAYOUT_KIND_PROSE || !self->retrievable ||
	     self->is_front_matter || self->is_toc_entry || self->possible_table_continuation ||
	     self->unit_position))
		return SP_RAISE_INT(&StandardSchemaError,
				    "layout evidence needs source unit schema 2");

	if (require_sha(self->source_pdf_sha256, "source_pdf_sha256") < 0 ||
	    require_sha(self->source_content_sha256, "source_content_sha256") < 0)
		return -1;

	if (strcmp(standard_schema_source_content_sha256(self->text),
		   self->source_content_sha256) != 0)
		return SP_RAISE_INT(&StandardSchemaError, "source content hash mismatch");

	return 0;
}

/**
 * @brief Serializes a unit exactly as its schema version stored it.
 *
 * @param self  Unit to serialize.
 * @return A dict, fields in declaration order; a unit older than schema 3
 *         has no table_structure key and one older than schema 2 no layout
 *         keys.
 */

sp_val *standard_document_unit_to_val(const struct standard_document_unit *self)
{
	sp_val *value = spv_dict_of(
		"source_id", opt_str(self->source_id),
		"standard_id", opt_str(self->standard_id),
		"revision", opt_str(self->revision),
		"section", opt_str(self->section),
		"page", spv_int(self->page),
		"heading_path", spv_from_strv(self->heading_path),
		"content_type", spv_str(standard_content_type_str(self->content_type)),
		"modality", spv_str(standard_modality_str(self->modality)),
		"text", opt_str(self->text),
		"source_pdf_sha256", opt_str(self->source_pdf_sha256),
		"source_content_sha256", opt_str(self->source_content_sha256),
		"extractor_version", opt_str(self->extractor_version),
		"parent_source_id", opt_str(self->parent_source_id),
		"cross_references", spv_from_strv(self->cross_references),
		"warnings", spv_from_strv(self->warnings),
		"needs_review", spv_bool(self->needs_review),
		"needs_structured_review", spv_bool(self->needs_structured_review),
		"schema_version", spv_int(self->schema_version), NULL);

	/*
	 * A unit serializes exactly as it was stored, so an already-ingested
	 * corpus keeps its fingerprint while the schema grows underneath it.
	 */

	if (self->schema_version >= 2) {
		spv_set(value, "layout_kind", spv_str(standard_layout_kind_str(self->layout_kind)));
		spv_set_bool(value, "retrievable", self->retrievable);
		spv_set_bool(value, "is_front_matter", self->is_front_matter);
		spv_set_bool(value, "is_toc_entry", self->is_toc_entry);
		spv_set_bool(value, "possible_table_continuation",
			     self->possible_table_continuation);
		spv_set_int(value, "unit_position", self->unit_position);
	}

	if (self->schema_version >= 3)
		spv_set(value, "table_structure",
			self->table_structure
				? standard_table_structure_to_val(self->table_structure)
				: NULL);

	return value;
}

/**
 * @brief Reads and validates a unit; an absent schema_version means 1.
 *
 * Fields newer than the unit's own schema version are dropped, so the unit
 * keeps producing the fingerprint it was stored under.
 *
 * @param raw  Dict to read.
 * @return The unit; NULL with a pending error on failure.
 * @exception StandardSchemaError "malformed source unit: ..." when a field
 *            is missing, mistyped, unknown or invalid.
 */

struct standard_document_unit *standard_document_unit_from_val(const sp_val *raw)
{
	struct standard_document_unit *self = standard_document_unit_new();
	sp_val *value, *table_structure;
	int64_t schema_version;
	int index;
	static const char *const listed[] = { "heading_path", "cross_references", "warnings" };

	if (!spv_is_dict(raw)) {
		sp_raise(&TypeError, "'%s' object is not iterable", raw ? "object" : "NoneType");
		return static_cast<struct standard_document_unit*>(malformed("malformed source unit"));
	}

	value = spv_copy(raw);
	if (!spv_has(value, "content_type")) {
		sp_raise(&KeyError, "'content_type'");
		return static_cast<struct standard_document_unit*>(malformed("malformed source unit"));
	}

	if (parse_enum(spv_get(value, "content_type"), "StandardContentType", content_type_names,
		       SP_ARRAY_LEN(content_type_names), &index) < 0)
		return static_cast<struct standard_document_unit*>(malformed("malformed source unit"));

	self->content_type = (enum standard_content_type)index;
	if (!spv_has(value, "modality")) {
		sp_raise(&KeyError, "'modality'");
		return static_cast<struct standard_document_unit*>(malformed("malformed source unit"));
	}

	if (parse_enum(spv_get(value, "modality"), "StandardModality", modality_names,
		       SP_ARRAY_LEN(modality_names), &index) < 0)
		return static_cast<struct standard_document_unit*>(malformed("malformed source unit"));

	self->modality = (enum standard_modality)index;

	/* An absent version means v1: the field was added with v2. */

	if (!spv_has(value, "schema_version"))
		spv_set_int(value, "schema_version", 1);

	if (to_int(spv_get(value, "schema_version"), &schema_version) < 0)
		return static_cast<struct standard_document_unit*>(malformed("malformed source unit"));

	/*
	 * A stored v1 unit is read back as v1, layout fields dropped, so it
	 * keeps producing the fingerprint it was stored under.
	 */

	if (schema_version < 3) {
		spv_del(value, "table_structure");
	} else {
		table_structure = spv_get(value, "table_structure");
		if (spv_truthy(table_structure)) {
			self->table_structure = standard_table_structure_from_val(table_structure);
			if (!self->table_structure)
				return static_cast<struct standard_document_unit*>(malformed("malformed source unit"));
		}
	}

	if (schema_version < 2) {
		for (size_t i = 0; i < SP_ARRAY_LEN(unit_schema_2_fields); i++)
			spv_del(value, unit_schema_2_fields[i]);
	} else if (spv_has(value, "layout_kind")) {
		if (parse_enum(spv_get(value, "layout_kind"), "StandardLayoutKind",
			       layout_kind_names, SP_ARRAY_LEN(layout_kind_names), &index) < 0)
			return static_cast<struct standard_document_unit*>(malformed("malformed source unit"));

		self->layout_kind = (enum standard_layout_kind)index;
	}

	for (size_t i = 0; i < SP_ARRAY_LEN(listed); i++)
		spv_set(value, listed[i], get_or(value, listed[i], spv_list()));

	if (bind_fields("StandardDocumentUnit", unit_fields, SP_ARRAY_LEN(unit_fields), value,
			self) < 0 ||
	    standard_document_unit_post_init(self) < 0)
		return static_cast<struct standard_document_unit*>(malformed("malformed source unit"));

	return self;
}

/* StandardIngestionManifest */

#define M(f, k, r) { #f, k, r, offsetof(struct standard_ingestion_manifest, f) }

static const struct field_spec ingestion_fields[] = {
	M(standard_id, F_STR, true),
	M(revision, F_STR, true),
	M(source_pdf_sha256, F_STR, true),
	M(logical_source_filename, F_STR, true),
	M(ingestion_timestamp, F_STR, true),
	M(extractor_version, F_STR, true),
	M(page_count, F_INT, true),
	M(canonical_unit_count, F_INT, true),
	M(section_count, F_INT, true),
	M(requirement_count, F_INT, true),
	M(recommendation_count, F_INT, true),
	M(definition_count, F_INT, true),
	M(table_figure_marker_count, F_INT, true),
	M(warnings, F_STRV, true),
	M(extraction_errors, F_STRV, true),
	M(human_validation_status, F_SPECIAL, true),
	M(corpus_manifest_sha256, F_STR, true),
	M(source_origin, F_STR, false),
	M(raw_pdf_retained, F_BOOL, false),
	M(corpus_schema_version, F_INT, false),
	M(schema_version, F_INT, false),
};

#undef M

/**
 * @brief Allocates an ingestion manifest holding the defaults.
 *
 * @return The manifest; its required fields are zero until the caller sets
 *         them, warnings and extraction_errors are empty.
 */

struct standard_ingestion_manifest *standard_ingestion_manifest_new(void)
{
	struct standard_ingestion_manifest *self = SP_NEW(struct standard_ingestion_manifest);

	self->warnings = sp_strv_new();
	self->extraction_errors = sp_strv_new();
	self->source_origin = "LICENSED_STANDARD";
	self->corpus_schema_version = STANDARD_SCHEMA_STANDARD_SCHEMA_VERSION;
	self->schema_version = STANDARD_SCHEMA_STANDARD_SCHEMA_VERSION;

	return self;
}

/**
 * @brief Validates an ingestion manifest once its fields are set.
 *
 * @param self  Manifest to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when a hash is malformed, the document is
 *            empty or a schema version is unsupported.
 */

int standard_ingestion_manifest_post_init(const struct standard_ingestion_manifest *self)
{
	if (require_sha(self->source_pdf_sha256, "source_pdf_sha256") < 0 ||
	    require_sha(self->corpus_manifest_sha256, "corpus_manifest_sha256") < 0)
		return -1;

	if (self->page_count < 1 || self->canonical_unit_count < 1)
		return SP_RAISE_INT(&StandardSchemaError,
				    "manifest must describe a non-empty document");

	if (self->schema_version != STANDARD_SCHEMA_STANDARD_SCHEMA_VERSION)
		return SP_RAISE_INT(&StandardSchemaError, "unsupported ingestion manifest schema");

	if (!version_in(standard_schema_supported_corpus_schema_versions, 3,
			self->corpus_schema_version))
		return SP_RAISE_INT(&StandardSchemaError, "unsupported corpus schema version");

	return 0;
}

/**
 * @brief Serializes an ingestion manifest, fields in declaration order.
 *
 * @param self  Manifest to serialize.
 * @return A dict with one key per field.
 */

sp_val *standard_ingestion_manifest_to_val(const struct standard_ingestion_manifest *self)
{
	return spv_dict_of(
		"standard_id", opt_str(self->standard_id),
		"revision", opt_str(self->revision),
		"source_pdf_sha256", opt_str(self->source_pdf_sha256),
		"logical_source_filename", opt_str(self->logical_source_filename),
		"ingestion_timestamp", opt_str(self->ingestion_timestamp),
		"extractor_version", opt_str(self->extractor_version),
		"page_count", spv_int(self->page_count),
		"canonical_unit_count", spv_int(self->canonical_unit_count),
		"section_count", spv_int(self->section_count),
		"requirement_count", spv_int(self->requirement_count),
		"recommendation_count", spv_int(self->recommendation_count),
		"definition_count", spv_int(self->definition_count),
		"table_figure_marker_count", spv_int(self->table_figure_marker_count),
		"warnings", spv_from_strv(self->warnings),
		"extraction_errors", spv_from_strv(self->extraction_errors),
		"human_validation_status",
		spv_str(human_validation_status_str(self->human_validation_status)),
		"corpus_manifest_sha256", opt_str(self->corpus_manifest_sha256),
		"source_origin", opt_str(self->source_origin),
		"raw_pdf_retained", spv_bool(self->raw_pdf_retained),
		"corpus_schema_version", spv_int(self->corpus_schema_version),
		"schema_version", spv_int(self->schema_version), NULL);
}

/**
 * @brief Reads and validates an ingestion manifest.
 *
 * @param raw  Dict to read.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardSchemaError "malformed ingestion manifest: ..." when a
 *            field is missing, mistyped, unknown or invalid.
 */

struct standard_ingestion_manifest *standard_ingestion_manifest_from_val(const sp_val *raw)
{
	struct standard_ingestion_manifest *self = standard_ingestion_manifest_new();
	sp_val *value;
	int index;

	if (!spv_is_dict(raw)) {
		sp_raise(&TypeError, "'%s' object is not iterable", raw ? "object" : "NoneType");
		return static_cast<struct standard_ingestion_manifest*>(malformed("malformed ingestion manifest"));
	}

	value = spv_copy(raw);
	if (!spv_has(value, "human_validation_status")) {
		sp_raise(&KeyError, "'human_validation_status'");
		return static_cast<struct standard_ingestion_manifest*>(malformed("malformed ingestion manifest"));
	}

	if (parse_enum(spv_get(value, "human_validation_status"), "HumanValidationStatus",
		       validation_status_names, SP_ARRAY_LEN(validation_status_names), &index) < 0)
		return static_cast<struct standard_ingestion_manifest*>(malformed("malformed ingestion manifest"));

	self->human_validation_status = (enum human_validation_status)index;
	spv_set(value, "warnings", get_or(value, "warnings", spv_list()));
	spv_set(value, "extraction_errors", get_or(value, "extraction_errors", spv_list()));
	if (bind_fields("StandardIngestionManifest", ingestion_fields,
			SP_ARRAY_LEN(ingestion_fields), value, self) < 0 ||
	    standard_ingestion_manifest_post_init(self) < 0)
		return static_cast<struct standard_ingestion_manifest*>(malformed("malformed ingestion manifest"));

	return self;
}

/* StandardIndexManifest */

#define I(f, k, r) { #f, k, r, offsetof(struct standard_index_manifest, f) }

static const struct field_spec index_fields[] = {
	I(standard_id, F_STR, true),
	I(revision, F_STR, true),
	I(source_pdf_sha256, F_STR, true),
	I(source_corpus_sha256, F_STR, true),
	I(index_type, F_STR, true),
	I(index_version, F_INT, true),
	I(indexer_version, F_STR, true),
	I(tokenizer_config_fingerprint, F_STR, true),
	I(index_fingerprint, F_STR, true),
	I(created_at, F_STR, true),
	I(schema_version, F_INT, false),
};

#undef I

/**
 * @brief Allocates an index manifest holding the defaults.
 *
 * @return The manifest; its required fields are zero until the caller sets them.
 */

struct standard_index_manifest *standard_index_manifest_new(void)
{
	struct standard_index_manifest *self = SP_NEW(struct standard_index_manifest);

	self->schema_version = STANDARD_SCHEMA_INDEX_SCHEMA_VERSION;

	return self;
}

/**
 * @brief Validates an index manifest once its fields are set.
 *
 * @param self  Manifest to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when a hash is malformed or the index is
 *            not a supported lexical index.
 */

int standard_index_manifest_post_init(const struct standard_index_manifest *self)
{
	if (require_sha(self->source_pdf_sha256, "source_pdf_sha256") < 0 ||
	    require_sha(self->source_corpus_sha256, "source_corpus_sha256") < 0 ||
	    require_sha(self->tokenizer_config_fingerprint, "tokenizer_config_fingerprint") < 0 ||
	    require_sha(self->index_fingerprint, "index_fingerprint") < 0)
		return -1;

	if (!sp_streq(self->index_type, "bm25") || self->index_version < 1)
		return SP_RAISE_INT(&StandardSchemaError, "unsupported lexical index");

	return 0;
}

/**
 * @brief Serializes an index manifest, fields in declaration order.
 *
 * @param self  Manifest to serialize.
 * @return A dict with one key per field.
 */

sp_val *standard_index_manifest_to_val(const struct standard_index_manifest *self)
{
	return spv_dict_of(
		"standard_id", opt_str(self->standard_id),
		"revision", opt_str(self->revision),
		"source_pdf_sha256", opt_str(self->source_pdf_sha256),
		"source_corpus_sha256", opt_str(self->source_corpus_sha256),
		"index_type", opt_str(self->index_type),
		"index_version", spv_int(self->index_version),
		"indexer_version", opt_str(self->indexer_version),
		"tokenizer_config_fingerprint", opt_str(self->tokenizer_config_fingerprint),
		"index_fingerprint", opt_str(self->index_fingerprint),
		"created_at", opt_str(self->created_at),
		"schema_version", spv_int(self->schema_version), NULL);
}

/**
 * @brief Reads and validates an index manifest.
 *
 * @param raw  Dict to read.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardSchemaError "malformed index manifest: ..." when a
 *            field is missing, mistyped, unknown or invalid.
 */

struct standard_index_manifest *standard_index_manifest_from_val(const sp_val *raw)
{
	struct standard_index_manifest *self = standard_index_manifest_new();

	if (bind_fields("StandardIndexManifest", index_fields, SP_ARRAY_LEN(index_fields), raw,
			self) < 0 ||
	    standard_index_manifest_post_init(self) < 0)
		return static_cast<struct standard_index_manifest*>(malformed("malformed index manifest"));

	return self;
}

/* StandardVectorIndexManifest */

#define V(f, k, r) { #f, k, r, offsetof(struct standard_vector_index_manifest, f) }

static const struct field_spec vector_index_fields[] = {
	V(standard_id, F_STR, true),
	V(revision, F_STR, true),
	V(source_pdf_sha256, F_STR, true),
	V(source_corpus_sha256, F_STR, true),
	V(embedding_model_id, F_STR, true),
	V(embedding_model_revision, F_STR, true),
	V(embedding_dimension, F_INT, true),
	V(normalization_policy, F_STR, true),
	V(vector_index_format, F_STR, true),
	V(vector_index_version, F_INT, true),
	V(indexed_source_count, F_INT, true),
	V(embedding_config_fingerprint, F_STR, true),
	V(vector_index_fingerprint, F_STR, true),
	V(created_at, F_STR, true),
	V(schema_version, F_INT, false),
};

#undef V

/**
 * @brief Allocates a vector index manifest holding the defaults.
 *
 * @return The manifest; its required fields are zero until the caller sets them.
 */

struct standard_vector_index_manifest *standard_vector_index_manifest_new(void)
{
	struct standard_vector_index_manifest *self = SP_NEW(struct standard_vector_index_manifest);

	self->schema_version = STANDARD_SCHEMA_INDEX_SCHEMA_VERSION;

	return self;
}

/**
 * @brief Validates a vector index manifest once its fields are set.
 *
 * @param self  Manifest to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when a hash is malformed or the index is
 *            not a supported vector index.
 */

int standard_vector_index_manifest_post_init(const struct standard_vector_index_manifest *self)
{
	bool known_format = self->vector_index_format &&
			    (sp_streq(self->vector_index_format,
				      standard_schema_vector_index_formats[0]) ||
			     sp_streq(self->vector_index_format,
				      standard_schema_vector_index_formats[1]));

	if (require_sha(self->source_pdf_sha256, "source_pdf_sha256") < 0 ||
	    require_sha(self->source_corpus_sha256, "source_corpus_sha256") < 0 ||
	    require_sha(self->embedding_config_fingerprint, "embedding_config_fingerprint") < 0 ||
	    require_sha(self->vector_index_fingerprint, "vector_index_fingerprint") < 0)
		return -1;

	if (sp_empty(self->embedding_model_id) || sp_empty(self->embedding_model_revision) ||
	    self->embedding_dimension < 1 || self->indexed_source_count < 1 ||
	    !sp_streq(self->normalization_policy, "l2-unit") || !known_format ||
	    self->vector_index_version < 1 ||
	    self->schema_version != STANDARD_SCHEMA_INDEX_SCHEMA_VERSION)
		return SP_RAISE_INT(&StandardSchemaError, "unsupported vector index");

	return 0;
}

/**
 * @brief Serializes a vector index manifest, fields in declaration order.
 *
 * @param self  Manifest to serialize.
 * @return A dict with one key per field.
 */

sp_val *standard_vector_index_manifest_to_val(const struct standard_vector_index_manifest *self)
{
	return spv_dict_of(
		"standard_id", opt_str(self->standard_id),
		"revision", opt_str(self->revision),
		"source_pdf_sha256", opt_str(self->source_pdf_sha256),
		"source_corpus_sha256", opt_str(self->source_corpus_sha256),
		"embedding_model_id", opt_str(self->embedding_model_id),
		"embedding_model_revision", opt_str(self->embedding_model_revision),
		"embedding_dimension", spv_int(self->embedding_dimension),
		"normalization_policy", opt_str(self->normalization_policy),
		"vector_index_format", opt_str(self->vector_index_format),
		"vector_index_version", spv_int(self->vector_index_version),
		"indexed_source_count", spv_int(self->indexed_source_count),
		"embedding_config_fingerprint", opt_str(self->embedding_config_fingerprint),
		"vector_index_fingerprint", opt_str(self->vector_index_fingerprint),
		"created_at", opt_str(self->created_at),
		"schema_version", spv_int(self->schema_version), NULL);
}

/**
 * @brief Reads and validates a vector index manifest.
 *
 * @param raw  Dict to read.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardSchemaError "malformed vector index manifest: ..." when
 *            a field is missing, mistyped, unknown or invalid.
 */

struct standard_vector_index_manifest *standard_vector_index_manifest_from_val(
	const sp_val *raw)
{
	struct standard_vector_index_manifest *self = standard_vector_index_manifest_new();

	if (bind_fields("StandardVectorIndexManifest", vector_index_fields,
			SP_ARRAY_LEN(vector_index_fields), raw, self) < 0 ||
	    standard_vector_index_manifest_post_init(self) < 0)
		return static_cast<struct standard_vector_index_manifest*>(malformed("malformed vector index manifest"));

	return self;
}

/* StandardCrossReferenceIndexManifest */

#define X(f, k, r) { #f, k, r, offsetof(struct standard_cross_reference_index_manifest, f) }

static const struct field_spec cross_reference_fields[] = {
	X(standard_id, F_STR, true),
	X(revision, F_STR, true),
	X(source_pdf_sha256, F_STR, true),
	X(source_corpus_sha256, F_STR, true),
	X(resolver_version, F_STR, true),
	X(resolved_count, F_INT, true),
	X(ambiguous_count, F_INT, true),
	X(unresolved_count, F_INT, true),
	X(cross_reference_index_fingerprint, F_STR, true),
	X(created_at, F_STR, true),
	X(schema_version, F_INT, false),
};

#undef X

/**
 * @brief Allocates a cross-reference index manifest holding the defaults.
 *
 * @return The manifest; its required fields are zero until the caller sets them.
 */

struct standard_cross_reference_index_manifest *standard_cross_reference_index_manifest_new(
	void)
{
	struct standard_cross_reference_index_manifest *self =
		SP_NEW(struct standard_cross_reference_index_manifest);

	self->schema_version = STANDARD_SCHEMA_INDEX_SCHEMA_VERSION;

	return self;
}

/**
 * @brief Validates a cross-reference index manifest once its fields are set.
 *
 * @param self  Manifest to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when a hash is malformed, the resolver is
 *            unnamed, the schema unknown or a count negative.
 */

int standard_cross_reference_index_manifest_post_init(
	const struct standard_cross_reference_index_manifest *self)
{
	int64_t lowest = self->resolved_count;

	if (require_sha(self->source_pdf_sha256, "source_pdf_sha256") < 0 ||
	    require_sha(self->source_corpus_sha256, "source_corpus_sha256") < 0 ||
	    require_sha(self->cross_reference_index_fingerprint,
			"cross_reference_index_fingerprint") < 0)
		return -1;

	if (self->ambiguous_count < lowest)
		lowest = self->ambiguous_count;
	if (self->unresolved_count < lowest)
		lowest = self->unresolved_count;

	if (sp_empty(self->resolver_version) ||
	    self->schema_version != STANDARD_SCHEMA_INDEX_SCHEMA_VERSION || lowest < 0)
		return SP_RAISE_INT(&StandardSchemaError, "unsupported cross-reference index");

	return 0;
}

/**
 * @brief Serializes a cross-reference index manifest, fields in declaration order.
 *
 * @param self  Manifest to serialize.
 * @return A dict with one key per field.
 */

sp_val *standard_cross_reference_index_manifest_to_val(
	const struct standard_cross_reference_index_manifest *self)
{
	return spv_dict_of(
		"standard_id", opt_str(self->standard_id),
		"revision", opt_str(self->revision),
		"source_pdf_sha256", opt_str(self->source_pdf_sha256),
		"source_corpus_sha256", opt_str(self->source_corpus_sha256),
		"resolver_version", opt_str(self->resolver_version),
		"resolved_count", spv_int(self->resolved_count),
		"ambiguous_count", spv_int(self->ambiguous_count),
		"unresolved_count", spv_int(self->unresolved_count),
		"cross_reference_index_fingerprint",
		opt_str(self->cross_reference_index_fingerprint),
		"created_at", opt_str(self->created_at),
		"schema_version", spv_int(self->schema_version), NULL);
}

/**
 * @brief Reads and validates a cross-reference index manifest.
 *
 * @param raw  Dict to read.
 * @return The manifest; NULL with a pending error on failure.
 * @exception StandardSchemaError "malformed cross-reference index manifest:
 *            ..." when a field is missing, mistyped, unknown or invalid.
 */

struct standard_cross_reference_index_manifest *
standard_cross_reference_index_manifest_from_val(const sp_val *raw)
{
	struct standard_cross_reference_index_manifest *self =
		standard_cross_reference_index_manifest_new();

	if (bind_fields("StandardCrossReferenceIndexManifest", cross_reference_fields,
			SP_ARRAY_LEN(cross_reference_fields), raw, self) < 0 ||
	    standard_cross_reference_index_manifest_post_init(self) < 0)
		return static_cast<struct standard_cross_reference_index_manifest*>(malformed("malformed cross-reference index manifest"));

	return self;
}

/* StandardCitation */

/**
 * @brief Allocates an empty citation.
 *
 * @return The citation; every field is zero until the caller sets it.
 */

struct standard_citation *standard_citation_new(void)
{
	return SP_NEW(struct standard_citation);
}

/**
 * @brief Validates a citation once its fields are set.
 *
 * @param self  Citation to validate.
 * @return 0, or -1 with a pending error.
 * @exception StandardSchemaError when the source id is malformed or the page
 *            is not positive.
 */

int standard_citation_post_init(const struct standard_citation *self)
{
	if (!is_source_id(self->source_id) || self->page < 1)
		return SP_RAISE_INT(&StandardSchemaError, "malformed citation identity");

	return 0;
}

/**
 * @brief Renders a citation the way an answer prints it.
 *
 * @param self  Citation to render.
 * @return "[<standard> <revision> §<section>, p.<page>, source <id>]", the
 *         section part left out when there is none.
 */

char *standard_citation_render(const struct standard_citation *self)
{
	char *section = const_cast<char*>(!sp_empty(self->section) ? sp_fmt(" §%s", self->section) : "");

	return sp_fmt("[%s %s%s, p.%lld, source %s]", self->standard_id, self->revision, section,
		      (long long)self->page, self->source_id);
}

/**
 * @brief Serializes a citation together with its rendered form.
 *
 * @param self  Citation to serialize.
 * @return A dict with one key per field, then "rendered".
 */

sp_val *standard_citation_to_val(const struct standard_citation *self)
{
	return spv_dict_of("standard_id", opt_str(self->standard_id),
			   "revision", opt_str(self->revision),
			   "section", opt_str(self->section),
			   "page", spv_int(self->page),
			   "source_id", opt_str(self->source_id),
			   "rendered", spv_str(standard_citation_render(self)), NULL);
}
