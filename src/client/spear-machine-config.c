/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-machine-config program. */

#include <common/sp.h>
#include <client/cli/machine_config.h>

/**
 * @brief Starts spear-machine-config.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, machine_config_main);
}
