/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Human corrections to extracted metadata, kept apart from the extraction.
 *
 * A provision's words are authoritative and its stored metadata advisory, but
 * a reviewer who has read the page must be able to record what is actually
 * true without anyone editing the licensed extraction. So corrections live
 * beside it: extracted metadata + correction overlay -> effective metadata.
 *
 * A correction names the provision by identity and carries the reviewer, the
 * date, the hash of the text it was made against and a reason. It goes stale
 * the moment that text changes. Nothing here writes corrections: an empty
 * overlay is the normal state.
 */

#ifndef CONTEXT_METADATA_OVERLAY_H
#define CONTEXT_METADATA_OVERLAY_H

#include <common/sp.h>

class Correction;
class ProvisionKey;
class ProvisionRecord;

/** Status of a correction against the current extraction. */

#define METADATA_OVERLAY_ACTIVE "ACTIVE"
#define METADATA_OVERLAY_STALE "STALE"
#define METADATA_OVERLAY_UNKNOWN_PROVISION "UNKNOWN_PROVISION"

/**
 * @brief One reviewer correction to one metadata field of one provision.
 */

class Correction {
public:
	ProvisionKey *key;
	const char *field;
	const char *value;
	const char *reviewer;
	const char *reviewed_at;
	const char *provision_text_sha256; /**< hash of the text it was made against */
	const char *reason;

	/**
	 * @brief Allocates an empty correction.
	 *
	 * @return A zeroed correction.
	 */

	static Correction *create();

	/**
	 * @brief Renders a correction as it is stored in an overlay document.
	 *
	 * @param self  Correction.
	 * @return A dict with the provision identity and every other field.
	 */

	static sp_val *to_dict(const Correction *self);
};

/**
 * @brief Gives the fields a correction may change.
 *
 * Only metadata: the text is the licensed document and is never overlaid.
 *
 * @return The set "content_type", "modality".
 */

const Set *metadata_overlay_correctable(void);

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

Map *metadata_overlay_load(const sp_val *document);

/**
 * @brief Tells whether a correction still applies to a provision.
 *
 * @param correction  Correction.
 * @param record      Provision as extracted now; NULL when it no longer exists.
 * @return METADATA_OVERLAY_UNKNOWN_PROVISION, METADATA_OVERLAY_STALE when the
 *         text changed since the review, else METADATA_OVERLAY_ACTIVE.
 */

const char *metadata_overlay_status_of(const Correction *correction,
				       const ProvisionRecord *record);

/**
 * @brief Gives the metadata to act on: the extraction plus any live correction.
 *
 * A stale correction is ignored, never silently applied.
 *
 * @param record   Provision as extracted.
 * @param overlay  Overlay from metadata_overlay_load(); may be NULL.
 * @return A dict with the keys content_type and modality.
 */

sp_val *metadata_overlay_effective(const ProvisionRecord *record,
				   const Map *overlay);

/**
 * @brief Lists every correction with its status.
 *
 * @param overlay  Overlay from metadata_overlay_load(); may be NULL.
 * @param records  Map from the provision key's text to ProvisionRecord *.
 * @return A list of dicts with the keys provision, field, value, reviewer and
 *         status, ordered by provision; empty for an empty overlay.
 */

sp_val *metadata_overlay_report(const Map *overlay, const Map *records);

#endif
