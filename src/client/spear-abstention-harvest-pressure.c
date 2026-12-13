/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-abstention-harvest-pressure program. */

#include <common/sp.h>
#include <client/eval/abstention/harvest_pressure.h>

/**
 * @brief Starts spear-abstention-harvest-pressure.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, harvest_pressure_main);
}
