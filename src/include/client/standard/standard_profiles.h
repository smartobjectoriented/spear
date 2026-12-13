/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Per-standard role profiles, loaded from the store and never hardcoded.
 *
 * A standard whose roles mean something other than the conventional reading
 * ships a profile beside its ingested revision in the store. It travels with
 * the document and is never named in this source; a standard with no profile
 * uses the conventional taxonomy. This module only knows how to load one.
 */

#ifndef STANDARD_STANDARD_PROFILES_H
#define STANDARD_STANDARD_PROFILES_H

#include <common/sp.h>

struct role_taxonomy;
struct standard_store;

/** Name of the profile file inside a revision's directory. */

#define STANDARD_PROFILES_PROFILE_FILE "profile.json"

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
						     const char *revision);

#endif
