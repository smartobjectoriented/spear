/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

Correction *Correction::create()
{
	return SP_NEW(Correction);
}

/**
 * @brief Gives the fields a correction may change.
 *
 * Only metadata: the text is the licensed document and is never overlaid.
 *
 * @return The set "content_type", "modality".
 */

const Set *metadata_overlay_correctable(void)
{
	static Set *fields;

	if (!fields)
		fields = Set::of("content_type", "modality", NULL);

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
 * @return A map from the provision key's text to a Vec of
 *         Correction *; NULL with a pending error on failure.
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when the file is not JSON.
 */

Map *metadata_overlay_load(const sp_val *document)
{
	Map *found = Map::create();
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
		return static_cast<Map*>(sp_raise(&AttributeError, "object has no attribute 'get'"));

	/* A null list of corrections is an empty overlay, like a missing one. */

	corrections = spv_get(document, "corrections");

	if (spv_is_none(corrections))
		corrections = spv_list();

	if (!spv_is_list(corrections))
		return static_cast<Map*>(sp_raise(&TypeError, "'%s' object is not iterable",
				spv_is_dict(corrections) ? "dict" : "scalar"));

	SPV_LIST_FOREACH(corrections, entry) {
		sp_val *field = spv_get(entry, "field");
		sp_val *identity;
		Correction *correction;
		Vec *list;
		char *name;

		if (!spv_is_dict(entry))
			return static_cast<Map*>(sp_raise(&AttributeError, "object has no attribute 'get'"));

		if (!spv_is_str(field) || !Set::has(metadata_overlay_correctable(),
						      spv_as_str(field)))
			continue;

		identity = spv_get(entry, "identity");

		if (!spv_truthy(identity))
			identity = spv_dict();

		correction = Correction::create();
		correction->key = ProvisionKey::create(text_or_empty(identity, "section"),
						    text_or_empty(identity, "kind"),
						    spv_get(identity, "ordinal"));
		correction->field = spv_as_str(field);
		correction->value = text_or_empty(entry, "value");
		correction->reviewer = text_or_empty(entry, "reviewer");
		correction->reviewed_at = text_or_empty(entry, "reviewed_at");
		correction->provision_text_sha256 = text_or_empty(entry, "provision_text_sha256");
		correction->reason = text_or_empty(entry, "reason");
		name = ProvisionIdentityKey::str(correction->key);
		list = static_cast<Vec*>(found->setdefault(name, Vec::create()));
		list->push(correction);
	}

	return found;
}
