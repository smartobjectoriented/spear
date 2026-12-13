/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Where this installation keeps what a session accumulates.
 *
 * One answer, in one place: the contract is the environment variable, and
 * the default is where a workstation puts it when nobody has said otherwise.
 */

#include "state/state_paths.h"

#include <stdlib.h>

#include "sp_fs.h"

static const char *test_root;

const char *state_paths_default(void)
{
	static const char *dflt;

	if (!dflt)
		dflt = sp_path_div(sp_path_home(), ".local", "state", "spear", NULL);

	return dflt;
}

const char *state_paths_state_dir(void)
{
	const char *configured = sp_env_get("SPEAR_STATE_DIR", NULL);

	return sp_empty(configured) ? state_paths_default() : sp_path_pure(configured);
}

const char *state_paths_common_dir(void)
{
	const char *configured = sp_env_get("SPEAR_COMMON_STATE_DIR", NULL);

	return sp_empty(configured) ? NULL : sp_path_pure(configured);
}

const char *state_paths_standards_root(void)
{
	const char *configured = sp_env_get("SPEAR_STANDARDS_ROOT", NULL);

	if (!sp_empty(configured))
		return sp_path_pure(configured);

	return sp_path_div(state_paths_state_dir(), "standards", NULL);
}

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
