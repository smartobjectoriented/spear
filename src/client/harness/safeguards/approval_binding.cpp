/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

sp_val *Approval::binding_key_of(const sp_val *entry)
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

		return ProvisionIdentityKey::to_val(
			TableRowKey::create(section, spv_to_str(spv_get(identity, "table")), row));
	}

	if (sp_streq(kind, PROVISION_IDENTITY_SCOPE_PREAMBLE) &&
	    spv_truthy(spv_get(identity, "discriminator")))
		return ProvisionIdentityKey::to_val(
			ScopePreambleKey::create(section,
						 spv_to_str(spv_get(identity, "discriminator"))));

	ordinal = spv_get(identity, "ordinal");

	if (spv_is_str(ordinal) && !sp_isdigit(spv_as_str(ordinal))) {
		/*
		 * "Table 8.3.1-1 bit 20": the row's own key is the ordinal. Reducing
		 * it to None would collapse several approved rows onto one identity.
		 */

		Strv *digits = Re::findall_p("\\d+", 0, spv_as_str(ordinal));

		ordinal = digits && digits->len ? spv_str(digits->items[digits->len - 1]) : NULL;
	}

	if (ordinal && sp_isdigit(spv_to_str(ordinal))) {
		int64_t value;

		if (!to_int(ordinal, &value))
			return NULL;

		number = spv_int(value);
	}

	return ProvisionIdentityKey::to_val(ProvisionKey::create(section, kind, number));
}

/**
 * @brief The identity behind a key value, as this module keys its maps.
 *
 * @param key  A key value as Approval::binding_key_of() gives it.
 * @return The full text of the identity; "" when key holds none.
 */

static const char *identity_text(const sp_val *key)
{
	const ProvisionIdentityKey *base = ProvisionIdentityKey::from_val(key);

	return base ? ProvisionIdentityKey::id(base) : "";
}

/**
 * @brief Reads the approvals of a file, keyed by identity not by unit.
 *
 * @param path  JSON document holding an "approvals" list.
 * @return The approvals, see Approval::binding_load_document(); NULL with a
 *         pending error on failure.
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when the file is not JSON.
 * @exception KeyError, ValueError, TypeError, AttributeError as
 *            Approval::binding_key_of() and Approval::binding_load_document().
 */

Map *Approval::binding_load(const char *path)
{
	const char *text = sp_fs_read_text(path);
	sp_val *document;

	if (!text)
		return NULL;

	document = sp_json_loads(text);

	if (!document && sp_err())
		return NULL;

	return Approval::binding_load_document(document);
}

/**
 * @brief The approvals of a document already read, keyed by identity not by unit.
 *
 * Two records naming the same identity leave the later one, at the place of
 * the first. The map's keys are this module's own full text of an identity,
 * which two identities never share; look an identity up with
 * Approval::binding_status_of() and read the map by its values.
 *
 * @param document  Dict holding an "approvals" list; none when it is absent.
 * @return Identity -> approval record (`sp_val *`), in the order of the
 *         document; NULL with a pending error on failure.
 * @exception AttributeError when the document is not a dict.
 * @exception KeyError, ValueError, TypeError, AttributeError as
 *            Approval::binding_key_of().
 */

Map *Approval::binding_load_document(const sp_val *document)
{
	Map *found = Map::create();
	const sp_val *approvals;
	const sp_val *entry;

	if (!dict_get(document, "approvals", &approvals))
		return NULL;

	if (!spv_has(document, "approvals"))
		return found;

	if (!spv_is_list(approvals))
		return static_cast<Map*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(approvals)));

	SPV_LIST_FOREACH(approvals, entry) {
		sp_val *key = Approval::binding_key_of(entry);

		if (!key)
			return NULL;

		found->set(identity_text(key), (void *)entry);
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
 * @param ledger_records  Vector of ProvisionRecord * to pick from.
 * @return The record, or NULL, with no error, when none or several match.
 */

const ProvisionRecord *Approval::binding_instance_for(const sp_val *entry,
							      const sp_val *key,
							      const Vec *ledger_records)
{
	const ProvisionIdentityKey *wanted = ProvisionIdentityKey::from_val(key);
	const sp_val *source = spv_get(entry, "carrying_source_id");
	const sp_val *digest = spv_get(entry, "unit_text_sha256");
	const ProvisionRecord *found = NULL;
	size_t count = 0;
	size_t i;

	for (i = 0; ledger_records && i < ledger_records->len; i++) {
		const ProvisionRecord *record = static_cast<const ProvisionRecord*>(ledger_records->items[i]);

		if (!ProvisionIdentityKey::eq(record->key, wanted))
			continue;

		if (spv_truthy(source) && !same_text(record->source_id, source))
			continue;

		if (spv_truthy(digest) &&
		    !same_text(record->unit_text_sha256(), digest))
			continue;

		if (!count++)
			found = record;
	}

	return count == 1 ? found : NULL;
}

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
	const Approval *x = static_cast<const Approval*>(a);
	const Approval *y = static_cast<const Approval*>(b);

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
 * @param approvals  What Approval::binding_load() returned.
 * @param records    Printed key -> ProvisionRecord *, from the live
 *                   store; NULL when a ledger is given.
 * @param ledger     Vector of ProvisionRecord *; NULL when a store
 *                   is given.
 * @return A list with one dict per approval, in the order of their printed
 *         keys: "provision", "instance_id" (None when no record was found),
 *         "expected_source_id", "status" and "detail". NULL with a pending
 *         error on failure.
 * @exception KeyError, ValueError, TypeError, AttributeError as
 *            Approval::binding_key_of().
 */

sp_val *Approval::binding_verify(const Map *approvals, const Map *records,
				 const Vec *ledger)
{
	Vec *entries = Map::values(approvals);
	Vec *sorted = Vec::create();
	Vec *pool;
	sp_val *report = spv_list();
	size_t i;
	size_t j;

	for (i = 0; i < entries->len; i++) {
		Approval *item = SP_NEW(Approval);

		item->entry = static_cast<const sp_val*>(entries->items[i]);
		item->key = Approval::binding_key_of(item->entry);

		if (!item->key)
			return NULL;

		item->printed = ProvisionIdentityKey::str(ProvisionIdentityKey::from_val(item->key));
		sorted->push(item);
	}

	sorted->sort(approval_cmp, NULL);
	pool = records ? Map::values(records) : (ledger ? (Vec *)ledger : Vec::create());

	for (i = 0; i < sorted->len; i++) {
		const Approval *item = static_cast<const Approval*>(sorted->items[i]);
		const ProvisionIdentityKey *key = ProvisionIdentityKey::from_val(item->key);
		const sp_val *expected = spv_get(item->entry, "carrying_source_id");
		const sp_val *digest = spv_get(item->entry, "unit_text_sha256");
		const ProvisionRecord *record = NULL;
		size_t matching = 0;
		sp_val *row;

		if (records)
			record = static_cast<const ProvisionRecord*>(records->get(item->printed));

		for (j = 0; j < pool->len; j++) {
			const ProvisionRecord *candidate = static_cast<const ProvisionRecord*>(pool->items[j]);

			if (ProvisionIdentityKey::eq(candidate->key, key))
				matching++;
		}

		if (!record && matching)
			record = Approval::binding_instance_for(item->entry, item->key, pool);

		row = spv_dict_of("provision", spv_str(item->printed),
				  "instance_id",
				  record ? spv_str(record->instance_id()->str())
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
			   !same_text(record->unit_text_sha256(), digest)) {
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
 * @param approvals  What Approval::binding_load() returned.
 * @param records    As Approval::binding_verify().
 * @param ledger     As Approval::binding_verify().
 * @return One of the APPROVAL_BINDING_ statuses, UNREVIEWED when no approval
 *         names the identity; NULL with a pending error on failure.
 * @exception KeyError, ValueError, TypeError, AttributeError as
 *            Approval::binding_key_of().
 */

const char *Approval::binding_status_of(const sp_val *key, const Map *approvals,
					const Map *records, const Vec *ledger)
{
	const char *identity = identity_text(key);
	Map *single;
	sp_val *report;

	if (!approvals->has(identity))
		return APPROVAL_BINDING_UNREVIEWED;

	single = Map::create();
	single->set(identity, approvals->get(identity));
	report = Approval::binding_verify(single, records, ledger);

	if (!report)
		return NULL;

	return spv_get_str(spv_at(report, 0), "status");
}
