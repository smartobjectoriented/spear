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

#endif
