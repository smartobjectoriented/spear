/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-bridge-stats program. */

#include <common/sp.h>
#include <client/bridge/bridge_stats.h>

/**
 * @brief Starts spear-bridge-stats.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, bridge_stats_main);
}
