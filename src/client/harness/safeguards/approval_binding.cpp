/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Human approval attaches to a provision, never to the unit that carried it.
 *
 * An approval names (section, kind, ordinal), or the structural key of a
 * table row or a scope block, and is checked against the provision text as
 * extracted today: an approval whose text has moved underneath it is stale.
 * Nothing here approves anything; it reports a status.
 */

#include <math.h>

#include <client/harness/safeguards/approval_binding.h>
#include <client/normative/provision_identity.h>
#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

/**
 * @brief The name a value's type is reported under in an error.
 *
 * @param value  Value of any kind; NULL is None.
 * @return The type name.
 */

static const char *type_name(const sp_val *value)
{
	switch (spv_kind(value)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return "object";
	}
}

/**
 * @brief Converts a value to an integer, as the integer constructor does.
 *
 * @param value  Number or decimal text.
 * @param out    Receives the integer.
 * @return true on success; false with a pending error.
 * @exception ValueError when the text is no integer, or the number is NaN.
 * @exception OverflowError when the number is infinite.
 * @exception TypeError when the value is neither a number nor text.
 */

static bool to_int(const sp_val *value, int64_t *out)
{
	switch (spv_kind(value)) {
	case SPV_BOOL:
		*out = value->u.b ? 1 : 0;

		return true;
	case SPV_INT:
		*out = value->u.i;

		return true;
	case SPV_FLOAT:
		if (isnan(value->u.f)) {
			sp_raise(&ValueError, "cannot convert float NaN to integer");

			return false;
		}

		if (isinf(value->u.f)) {
			sp_raise(&OverflowError, "cannot convert float infinity to integer");

			return false;
		}

		*out = (int64_t)value->u.f;

		return true;
	case SPV_STR:
		*out = sp_to_int(value->u.s);

		return !sp_err();
	default:
		sp_raise(&TypeError,
			 "int() argument must be a string, a bytes-like object or a real number, "
			 "not '%s'",
			 type_name(value));

		return false;
	}
}

/**
 * @brief Reads a key of a dict, refusing anything that is not one.
 *
 * @param value  The dict.
 * @param key    Key to read.
 * @param found  Receives the value; NULL (None) when the key is absent.
 * @return true on success; false with a pending error.
 * @exception AttributeError when value is not a dict.
 */

static bool dict_get(const sp_val *value, const char *key, const sp_val **found)
{
	if (!spv_is_dict(value)) {
		sp_raise(&AttributeError, "'%s' object has no attribute 'get'", type_name(value));

		return false;
	}

	*found = spv_get(value, key);

	return true;
}

/**
 * @brief The text of a field, "" when it is missing or empty.
 *
 * @param value  Field value.
 * @return Its text form.
 */

static const char *text_or_empty(const sp_val *value)
{
	return spv_truthy(value) ? spv_to_str(value) : "";
}

/**
 * @brief The evidence key an approval record names.
 *
 * Structural evidence first: a table row is identified by its table and its
 * own number, a scope block by its section and a local discriminator.
 * Neither is reduced to a provision key. An ordinal written as a phrase
 * keeps its trailing number.
 *
 * @param entry  One approval record; its "identity" dict names the provision.
 * @return The identity; NULL with a pending error on failure.
 * @exception KeyError when a table row's identity has no "row".
 * @exception ValueError when the row is not a number.
 * @exception TypeError when the row is neither a number nor text.
 * @exception AttributeError when the record or its identity is not a dict.
 */

sp_val *approval_binding_key_of(const sp_val *entry)
{
	const sp_val *identity;
	const sp_val *ordinal;
	const sp_val *kind_value;
	const char *section;
	const char *kind;
	sp_val *number = NULL;

	if (!dict_get(entry, "identity", &identity))
		return NULL;

	if (!spv_truthy(identity))
		identity = spv_dict();
	else if (!spv_is_dict(identity))
		return static_cast<sp_val*>(sp_raise(&AttributeError, "'%s' object has no attribute 'get'",
				type_name(identity)));

	kind_value = spv_get(identity, "kind");

	if (!spv_truthy(kind_value))
		kind_value = spv_get(identity, "provision_type");

	kind = text_or_empty(kind_value);
	section = text_or_empty(spv_get(identity, "section"));

	if (sp_streq(kind, PROVISION_IDENTITY_TABLE_ROW) && spv_truthy(spv_get(identity, "table"))) {
		int64_t row;

		if (!spv_has(identity, "row"))
			return static_cast<sp_val*>(sp_raise(&KeyError, "'row'"));

		if (!to_int(spv_get(identity, "row"), &row))
			return NULL;

		return provision_identity_key_to_val(
			&table_row_key_new(section, spv_to_str(spv_get(identity, "table")), row)->base);
	}

	if (sp_streq(kind, PROVISION_IDENTITY_SCOPE_PREAMBLE) &&
	    spv_truthy(spv_get(identity, "discriminator")))
		return provision_identity_key_to_val(
			&scope_preamble_key_new(section,
						spv_to_str(spv_get(identity, "discriminator")))
				 ->base);

	ordinal = spv_get(identity, "ordinal");

	if (spv_is_str(ordinal) && !sp_isdigit(spv_as_str(ordinal))) {
		/*
		 * "Table 8.3.1-1 bit 20": the row's own key is the ordinal. Reducing
		 * it to None would collapse several approved rows onto one identity.
		 */

		struct sp_strv *digits = sp_re_findall_p("\\d+", 0, spv_as_str(ordinal));

		ordinal = digits && digits->len ? spv_str(digits->items[digits->len - 1]) : NULL;
	}

	if (ordinal && sp_isdigit(spv_to_str(ordinal))) {
		int64_t value;

		if (!to_int(ordinal, &value))
			return NULL;

		number = spv_int(value);
	}

	return provision_identity_key_to_val(&provision_key_new(section, kind, number)->base);
}

/**
 * @brief The identity behind a key value, as this module keys its maps.
 *
 * @param key  A key value as approval_binding_key_of() gives it.
 * @return The full text of the identity; "" when key holds none.
 */

static const char *identity_text(const sp_val *key)
{
	const struct provision_identity_key *base = provision_identity_key_from_val(key);

	return base ? provision_identity_key_id(base) : "";
}

/**
 * @brief Reads the approvals of a file, keyed by identity not by unit.
 *
 * @param path  JSON document holding an "approvals" list.
 * @return The approvals, see approval_binding_load_document(); NULL with a
 *         pending error on failure.
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when the file is not JSON.
 * @exception KeyError, ValueError, TypeError, AttributeError as
 *            approval_binding_key_of() and approval_binding_load_document().
 */

struct sp_map *approval_binding_load(const char *path)
{
	const char *text = sp_fs_read_text(path);
	sp_val *document;

	if (!text)
		return NULL;

	document = sp_json_loads(text);

	if (!document && sp_err())
		return NULL;

	return approval_binding_load_document(document);
}

/**
 * @brief The approvals of a document already read, keyed by identity not by unit.
 *
 * Two records naming the same identity leave the later one, at the place of
 * the first. The map's keys are this module's own full text of an identity,
 * which two identities never share; look an identity up with
 * approval_binding_status_of() and read the map by its values.
 *
 * @param document  Dict holding an "approvals" list; none when it is absent.
 * @return Identity -> approval record (`sp_val *`), in the order of the
 *         document; NULL with a pending error on failure.
 * @exception AttributeError when the document is not a dict.
 * @exception KeyError, ValueError, TypeError, AttributeError as
 *            approval_binding_key_of().
 */

struct sp_map *approval_binding_load_document(const sp_val *document)
{
	struct sp_map *found = sp_map_new();
	const sp_val *approvals;
	const sp_val *entry;

	if (!dict_get(document, "approvals", &approvals))
		return NULL;

	if (!spv_has(document, "approvals"))
		return found;

	if (!spv_is_list(approvals))
		return static_cast<struct sp_map*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(approvals)));

	SPV_LIST_FOREACH(approvals, entry) {
		sp_val *key = approval_binding_key_of(entry);

		if (!key)
			return NULL;

		sp_map_set(found, identity_text(key), (void *)entry);
	}

	return found;
}

/**
 * @brief Whether a record field equals an approval's field.
 *
 * @param mine    The record's text.
 * @param theirs  The approval's value.
 * @return true when the value is text equal to the record's.
 */

static bool same_text(const char *mine, const sp_val *theirs)
{
	return spv_is_str(theirs) && sp_streq(mine, spv_as_str(theirs));
}

/**
 * @brief The single declaration an approval names.
 *
 * A printed label may name several declarations, so an approval recorded
 * against the label alone is not enough: the provenance and the text hash
 * must pick exactly one. More than one match is reported, never chosen.
 *
 * @param entry           The approval record.
 * @param key             The identity it names.
 * @param ledger_records  Vector of struct provision_record * to pick from.
 * @return The record, or NULL, with no error, when none or several match.
 */

const struct provision_record *approval_binding_instance_for(const sp_val *entry,
							     const sp_val *key,
							     const struct sp_vec *ledger_records)
{
	const struct provision_identity_key *wanted = provision_identity_key_from_val(key);
	const sp_val *source = spv_get(entry, "carrying_source_id");
	const sp_val *digest = spv_get(entry, "unit_text_sha256");
	const struct provision_record *found = NULL;
	size_t count = 0;
	size_t i;

	for (i = 0; ledger_records && i < ledger_records->len; i++) {
		const struct provision_record *record = static_cast<const struct provision_record*>(ledger_records->items[i]);

		if (!provision_identity_key_eq(record->key, wanted))
			continue;

		if (spv_truthy(source) && !same_text(record->source_id, source))
			continue;

		if (spv_truthy(digest) &&
		    !same_text(provision_record_unit_text_sha256(record), digest))
			continue;

		if (!count++)
			found = record;
	}

	return count == 1 ? found : NULL;
}

/**
 * @brief One approval with the identity it names, for sorting.
 */

struct approval {
	sp_val *key;          /**< identity, as approval_binding_key_of() gives it */
	const char *printed;  /**< what the identity prints as */
	const sp_val *entry;  /**< the approval record */
};

/**
 * @brief Orders two approvals by the printed form of their identity.
 *
 * @param a    First approval.
 * @param b    Second approval.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int approval_cmp(const void *a, const void *b, void *ctx)
{
	const struct approval *x = static_cast<const struct approval*>(a);
	const struct approval *y = static_cast<const struct approval*>(b);

	(void)ctx;

	return strcmp(x->printed, y->printed);
}

/**
 * @brief Checks each approval against the provisions as extracted now.
 *
 * The provisions come either as a store keyed by identity, where an
 * approval's provision is the one filed under its identity, or as a plain
 * ledger, where it is the single declaration the approval picks. Exactly one
 * of the two is given.
 *
 * @param approvals  What approval_binding_load() returned.
 * @param records    Printed key -> struct provision_record *, from the live
 *                   store; NULL when a ledger is given.
 * @param ledger     Vector of struct provision_record *; NULL when a store
 *                   is given.
 * @return A list with one dict per approval, in the order of their printed
 *         keys: "provision", "instance_id" (None when no record was found),
 *         "expected_source_id", "status" and "detail". NULL with a pending
 *         error on failure.
 * @exception KeyError, ValueError, TypeError, AttributeError as
 *            approval_binding_key_of().
 */

sp_val *approval_binding_verify(const struct sp_map *approvals, const struct sp_map *records,
				const struct sp_vec *ledger)
{
	struct sp_vec *entries = sp_map_values(approvals);
	struct sp_vec *sorted = sp_vec_new();
	struct sp_vec *pool;
	sp_val *report = spv_list();
	size_t i;
	size_t j;

	for (i = 0; i < entries->len; i++) {
		struct approval *item = SP_NEW(struct approval);

		item->entry = static_cast<const sp_val*>(entries->items[i]);
		item->key = approval_binding_key_of(item->entry);

		if (!item->key)
			return NULL;

		item->printed = provision_identity_key_str(provision_identity_key_from_val(item->key));
		sp_vec_push(sorted, item);
	}

	sp_vec_sort(sorted, approval_cmp, NULL);
	pool = records ? sp_map_values(records) : (ledger ? (struct sp_vec *)ledger : sp_vec_new());

	for (i = 0; i < sorted->len; i++) {
		const struct approval *item = static_cast<const struct approval*>(sorted->items[i]);
		const struct provision_identity_key *key = provision_identity_key_from_val(item->key);
		const sp_val *expected = spv_get(item->entry, "carrying_source_id");
		const sp_val *digest = spv_get(item->entry, "unit_text_sha256");
		const struct provision_record *record = NULL;
		size_t matching = 0;
		sp_val *row;

		if (records)
			record = static_cast<const struct provision_record*>(sp_map_get(records, item->printed));

		for (j = 0; j < pool->len; j++) {
			const struct provision_record *candidate = static_cast<const struct provision_record*>(pool->items[j]);

			if (provision_identity_key_eq(candidate->key, key))
				matching++;
		}

		if (!record && matching)
			record = approval_binding_instance_for(item->entry, item->key, pool);

		row = spv_dict_of("provision", spv_str(item->printed),
				  "instance_id",
				  record ? spv_str(provision_instance_id_str(
						   provision_record_instance_id(record)))
					 : NULL,
				  "expected_source_id", spv_copy(expected),
				  "status", spv_str(APPROVAL_BINDING_UNREVIEWED),
				  "detail", spv_str(""), NULL);

		if (!record && matching > 1) {
			spv_set_str(row, "status", APPROVAL_BINDING_AMBIGUOUS_INSTANCE);
			spv_set_str(row, "detail",
				    sp_fmt("%zu declarations carry this printed "
					   "label and the approval does not pick one",
					   matching));
			spv_append(report, row);
			continue;
		}

		if (!record) {
			spv_set_str(row, "status", APPROVAL_BINDING_EXTRACTION_MISMATCH);
			spv_set_str(row, "detail", "no provision with this identity in the store");
		} else if (spv_truthy(expected) && !same_text(record->source_id, expected)) {
			spv_set_str(row, "status", APPROVAL_BINDING_EXTRACTION_MISMATCH);
			spv_set_str(row, "detail",
				    sp_fmt("carried by %s, approval names %s", record->source_id,
					   spv_to_str(expected)));
		} else if (spv_truthy(digest) &&
			   !same_text(provision_record_unit_text_sha256(record), digest)) {
			spv_set_str(row, "status", APPROVAL_BINDING_STALE_APPROVAL);
			spv_set_str(row, "detail", "the unit text has changed since approval");
		} else {
			spv_set_str(row, "status", APPROVAL_BINDING_HUMAN_APPROVED);
		}

		spv_append(report, row);
	}

	return report;
}

/**
 * @brief One provision's status. Never inferred from a neighbour.
 *
 * @param key        Identity of the provision.
 * @param approvals  What approval_binding_load() returned.
 * @param records    As approval_binding_verify().
 * @param ledger     As approval_binding_verify().
 * @return One of the APPROVAL_BINDING_ statuses, UNREVIEWED when no approval
 *         names the identity; NULL with a pending error on failure.
 * @exception KeyError, ValueError, TypeError, AttributeError as
 *            approval_binding_key_of().
 */

const char *approval_binding_status_of(const sp_val *key, const struct sp_map *approvals,
				       const struct sp_map *records,
				       const struct sp_vec *ledger)
{
	const char *identity = identity_text(key);
	struct sp_map *single;
	sp_val *report;

	if (!sp_map_has(approvals, identity))
		return APPROVAL_BINDING_UNREVIEWED;

	single = sp_map_new();
	sp_map_set(single, identity, sp_map_get(approvals, identity));
	report = approval_binding_verify(single, records, ledger);

	if (!report)
		return NULL;

	return spv_get_str(spv_at(report, 0), "status");
}
