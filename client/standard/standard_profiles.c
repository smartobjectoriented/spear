/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Per-standard role profiles, loaded from the store and never hardcoded: a
 * standard whose roles depart from the conventional reading ships its own.
 */

#include "standard/standard_profiles.h"

#include "normative/normative_force.h"
#include "sp_fs.h"
#include "standard/standard_store.h"

struct role_taxonomy *standard_profiles_register_for(struct standard_store *store,
						     const char *standard_id,
						     const char *revision)
{
	char *dir, *path, *text;
	sp_val *data;
	struct role_taxonomy *taxonomy;

	dir = standard_store_revision_dir(store, standard_id, revision, false);
	if (!dir) {
		sp_err_clear();
		return NULL;
	}

	path = sp_path_join(dir, STANDARD_PROFILES_PROFILE_FILE, NULL);
	if (!sp_fs_is_file(path))
		return NULL;

	text = sp_fs_read_text(path);
	data = text ? sp_json_loads(text) : NULL;
	taxonomy = data ? role_taxonomy_from_mapping(data) : NULL;
	if (!taxonomy) {
		sp_err_clear();
		return NULL;
	}

	return normative_force_register_taxonomy(standard_id, taxonomy);
}
