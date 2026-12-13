/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Human corrections to extracted metadata, read from an overlay document kept
 * beside the extraction and applied only while the text they were made
 * against is unchanged.
 */

#include <client/context/metadata_overlay.h>

#include <client/normative/provision_identity.h>
#include <common/sp_fs.h>

/**
 * @brief Allocates an empty correction.
 *
 * @return A zeroed correction.
 */

struct correction *correction_new(void)
{
	return SP_NEW(struct correction);
}

/**
 * @brief Renders a correction as it is stored in an overlay document.
 *
 * @param self  Correction.
 * @return A dict with the provision identity and every other field.
 */

sp_val *correction_to_dict(const struct correction *self)
{
	const struct provision_identity_key *key = &self->key->base;
	sp_val *identity = spv_dict_of("section", spv_str(key->section), "kind",
				       spv_str(key->kind), "ordinal", self->key->ordinal, NULL);

	return spv_dict_of("identity", identity, "field", spv_str(self->field), "value",
			   spv_str(self->value), "reviewer", spv_str(self->reviewer), "reviewed_at",
			   spv_str(self->reviewed_at), "provision_text_sha256",
			   spv_str(self->provision_text_sha256), "reason", spv_str(self->reason),
			   NULL);
}

/**
 * @brief Gives the fields a correction may change.
 *
 * Only metadata: the text is the licensed document and is never overlaid.
 *
 * @return The set "content_type", "modality".
 */

const struct sp_set *metadata_overlay_correctable(void)
{
	static struct sp_set *fields;

	if (!fields)
		fields = sp_set_of("content_type", "modality", NULL);

	return fields;
}

/**
 * @brief Gives the text of an entry's value, or "" when it is missing or false.
 *
 * @param entry  Dict of an overlay entry.
 * @param key    Key to read.
 * @return The text form of the value.
 */

static char *text_or_empty(const sp_val *entry, const char *key)
{
	sp_val *value = spv_get(entry, key);

	return const_cast<char*>(spv_truthy(value) ? spv_to_str(value) : "");
}

/**
 * @brief Reads the corrections of an overlay document.
 *
 * Entries for a field that may not be corrected are dropped.
 *
 * @param document  Parsed overlay document, or a str value naming the JSON
 *                  file to read it from; NULL gives an empty overlay.
 * @return A map from the provision key's text to a struct sp_vec of
 *         struct correction *; NULL with a pending error on failure.
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when the file is not JSON.
 */

struct sp_map *metadata_overlay_load(const sp_val *document)
{
	struct sp_map *found = sp_map_new();
	sp_val *corrections, *entry;

	if (spv_is_str(document)) {
		char *text = sp_fs_read_text(spv_as_str(document));

		if (!text)
			return NULL;

		document = sp_json_loads(text);

		if (!document && sp_err())
			return NULL;
	}

	if (!spv_truthy(document))
		return found;

	if (!spv_is_dict(document))
		return static_cast<struct sp_map*>(sp_raise(&AttributeError, "object has no attribute 'get'"));

	/* A null list of corrections is an empty overlay, like a missing one. */

	corrections = spv_get(document, "corrections");

	if (spv_is_none(corrections))
		corrections = spv_list();

	if (!spv_is_list(corrections))
		return static_cast<struct sp_map*>(sp_raise(&TypeError, "'%s' object is not iterable",
				spv_is_dict(corrections) ? "dict" : "scalar"));

	SPV_LIST_FOREACH(corrections, entry) {
		sp_val *field = spv_get(entry, "field");
		sp_val *identity;
		struct correction *correction;
		struct sp_vec *list;
		char *name;

		if (!spv_is_dict(entry))
			return static_cast<struct sp_map*>(sp_raise(&AttributeError, "object has no attribute 'get'"));

		if (!spv_is_str(field) || !sp_set_has(metadata_overlay_correctable(),
						      spv_as_str(field)))
			continue;

		identity = spv_get(entry, "identity");

		if (!spv_truthy(identity))
			identity = spv_dict();

		correction = correction_new();
		correction->key = provision_key_new(text_or_empty(identity, "section"),
						    text_or_empty(identity, "kind"),
						    spv_get(identity, "ordinal"));
		correction->field = spv_as_str(field);
		correction->value = text_or_empty(entry, "value");
		correction->reviewer = text_or_empty(entry, "reviewer");
		correction->reviewed_at = text_or_empty(entry, "reviewed_at");
		correction->provision_text_sha256 = text_or_empty(entry, "provision_text_sha256");
		correction->reason = text_or_empty(entry, "reason");
		name = provision_identity_key_str(&correction->key->base);
		list = static_cast<struct sp_vec*>(sp_map_setdefault(found, name, sp_vec_new()));
		sp_vec_push(list, correction);
	}

	return found;
}

/**
 * @brief Tells whether a correction still applies to a provision.
 *
 * @param correction  Correction.
 * @param record      Provision as extracted now; NULL when it no longer exists.
 * @return METADATA_OVERLAY_UNKNOWN_PROVISION, METADATA_OVERLAY_STALE when the
 *         text changed since the review, else METADATA_OVERLAY_ACTIVE.
 */

const char *metadata_overlay_status_of(const struct correction *correction,
				       const struct provision_record *record)
{
	if (!record)
		return METADATA_OVERLAY_UNKNOWN_PROVISION;

	if (!sp_empty(correction->provision_text_sha256) &&
	    !sp_streq(correction->provision_text_sha256, provision_record_text_sha256(record)))
		return METADATA_OVERLAY_STALE;

	return METADATA_OVERLAY_ACTIVE;
}

/**
 * @brief Gives the metadata to act on: the extraction plus any live correction.
 *
 * A stale correction is ignored, never silently applied.
 *
 * @param record   Provision as extracted.
 * @param overlay  Overlay from metadata_overlay_load(); may be NULL.
 * @return A dict with the keys content_type and modality.
 */

sp_val *metadata_overlay_effective(const struct provision_record *record,
				   const struct sp_map *overlay)
{
	sp_val *values = spv_dict_of("content_type", spv_str(record->content_type), "modality",
				     spv_str(record->modality), NULL);
	struct sp_vec *corrections = NULL;
	size_t i;

	/* Only a printed citation key can be the key of a correction. */

	if (overlay && provision_key_of(record->key))
		corrections = static_cast<struct sp_vec*>(sp_map_get(overlay, provision_identity_key_str(record->key)));

	for (i = 0; corrections && i < corrections->len; i++) {
		const struct correction *correction = static_cast<const struct correction*>(corrections->items[i]);

		if (sp_streq(metadata_overlay_status_of(correction, record),
			     METADATA_OVERLAY_ACTIVE))
			spv_set_str(values, correction->field, correction->value);
	}

	return values;
}

/**
 * @brief Lists every correction with its status.
 *
 * @param overlay  Overlay from metadata_overlay_load(); may be NULL.
 * @param records  Map from the provision key's text to struct provision_record *.
 * @return A list of dicts with the keys provision, field, value, reviewer and
 *         status, ordered by provision; empty for an empty overlay.
 */

sp_val *metadata_overlay_report(const struct sp_map *overlay, const struct sp_map *records)
{
	sp_val *rows = spv_list();
	struct sp_strv *keys;
	size_t i, j;

	if (!overlay)
		return rows;

	keys = sp_map_keys(overlay);
	sp_strv_sort(keys);

	for (i = 0; i < keys->len; i++) {
		const struct sp_vec *corrections = static_cast<const struct sp_vec*>(sp_map_get(overlay, keys->items[i]));
		const struct provision_record *record = static_cast<const struct provision_record*>(sp_map_get(records, keys->items[i]));

		for (j = 0; corrections && j < corrections->len; j++) {
			const struct correction *correction = static_cast<const struct correction*>(corrections->items[j]);

			spv_append(rows, spv_dict_of(
				"provision", spv_str(keys->items[i]), "field",
				spv_str(correction->field), "value", spv_str(correction->value),
				"reviewer", spv_str(correction->reviewer), "status",
				spv_str(metadata_overlay_status_of(correction, record)), NULL));
		}
	}

	return rows;
}
