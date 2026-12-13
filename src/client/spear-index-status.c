/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-index-status program. */

#include <common/sp.h>
#include <client/deploy/index_status.h>

/**
 * @brief Starts spear-index-status.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, index_status_main);
}
