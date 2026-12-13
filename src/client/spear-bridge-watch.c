/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-bridge-watch program. */

#include <common/sp.h>
#include <client/bridge/bridge_watch.h>

/**
 * @brief Starts spear-bridge-watch.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, bridge_watch_main);
}
