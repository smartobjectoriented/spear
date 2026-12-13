/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-consolidate program. */

#include <common/sp.h>
#include <client/deploy/consolidate.h>

/**
 * @brief Starts spear-consolidate.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, consolidate_main);
}
