/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-abstention-harvest-complement program. */

#include <common/sp.h>
#include <client/eval/abstention/harvest_complement.h>

/**
 * @brief Starts spear-abstention-harvest-complement.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, harvest_complement_main);
}
