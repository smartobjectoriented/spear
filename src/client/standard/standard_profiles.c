/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Per-standard role profiles, loaded from the store and never hardcoded: a
 * standard whose roles depart from the conventional reading ships its own.
 */

#include <client/standard/standard_profiles.h>

#include <client/normative/normative_force.h>
#include <common/sp_fs.h>
#include <client/standard/standard_store.h>

/**
 * @brief Registers the role taxonomy a standard ships in its store, if any.
 *
 * Best-effort and idempotent: a missing or unreadable profile leaves the
 * conventional reading in place, so a broken file never blocks a binding.
 *
 * @param store        Store holding the revision.
 * @param standard_id  Standard to load the profile of.
 * @param revision     Revision of that standard.
 * @return The registered taxonomy; NULL, with no pending error, when the
 *         revision ships no usable profile.
 */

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
