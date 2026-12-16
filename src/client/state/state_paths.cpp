/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Where this installation keeps what a session accumulates.
 *
 * One answer, in one place: the contract is the environment variable, and
 * the default is where a workstation puts it when nobody has said otherwise.
 */

#include <client/state/state_paths.h>

#include <stdlib.h>

#include <common/sp_fs.h>

static const char *test_root;

/**
 * @brief Where a workstation accumulates when SPEAR_STATE_DIR says nothing.
 *
 * @return `<home>/.local/state/spear`, computed once.
 */

const char *state_paths_default(void)
{
	static const char *dflt;

	if (!dflt)
		dflt = sp_path_div(sp_path_home(), ".local", "state", "spear", NULL);

	return dflt;
}

/**
 * @brief The state root: SPEAR_STATE_DIR, else the workstation default.
 *
 * @return The directory; it is not created.
 */

const char *state_paths_state_dir(void)
{
	const char *configured = sp_env_get("SPEAR_STATE_DIR", NULL);

	return sp_empty(configured) ? state_paths_default() : sp_path_pure(configured);
}

/**
 * @brief The common state root, SPEAR_COMMON_STATE_DIR.
 *
 * Read, never written: what a team ships to everyone who runs an image,
 * under each user's own state.
 *
 * @return The directory, or NULL when the variable is unset or empty.
 */

const char *state_paths_common_dir(void)
{
	const char *configured = sp_env_get("SPEAR_COMMON_STATE_DIR", NULL);

	return sp_empty(configured) ? NULL : sp_path_pure(configured);
}

/**
 * @brief The normative-standard store inside the state root.
 *
 * SPEAR_STANDARDS_ROOT moves the store without moving anything else a
 * session accumulates, so an extraction evaluation can read a second corpus
 * with the production store untouched.
 *
 * @return SPEAR_STANDARDS_ROOT, else `<state root>/standards`.
 */

const char *state_paths_standards_root(void)
{
	const char *configured = sp_env_get("SPEAR_STANDARDS_ROOT", NULL);

	if (!sp_empty(configured))
		return sp_path_pure(configured);

	return sp_path_div(state_paths_state_dir(), "standards", NULL);
}

/**
 * @brief Tells whether this process is a test run.
 *
 * @return true for a test program, false for the harness itself.
 */

bool state_paths_under_test(void)
{
	if (sp_env_has("SPEAR_UNDER_TEST"))
		return true;

	return sp_contains(sp_path_basename(sp_app_exe()), "test_");
}

/**
 * @brief Removes the temporary state root when the process exits.
 */

static void remove_test_root(void)
{
	if (test_root)
		sp_fs_rmtree(test_root, true);

	sp_err_clear();
}

/**
 * @brief A per-process temporary state root when this is a test run.
 *
 * A test that names no state is given this instead of the defaults, which
 * are a person's own: their index, their audit trail, their knowledge. The
 * directory is created on the first call and removed when the process exits.
 *
 * @return The directory, or NULL when this is not a test run.
 */

const char *state_paths_test_state_root(void)
{
	if (!state_paths_under_test())
		return NULL;

	if (!test_root) {
		test_root = sp_fs_mkdtemp("spear-test-state-", NULL, NULL);

		if (!test_root)
			return NULL;

		atexit(remove_test_root);
	}

	return test_root;
}
