/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-backend-select program. */

#include <common/sp.h>
#include <client/cli/backend_select.h>

/**
 * @brief Starts spear-backend-select.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, backend_select_main);
}
