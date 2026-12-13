/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-bake-state program. */

#include <common/sp.h>
#include <client/cli/bake_state.h>

/**
 * @brief Starts spear-bake-state.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, bake_state_main);
}
