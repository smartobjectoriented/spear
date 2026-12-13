/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-mount-trees program. */

#include <common/sp.h>
#include <client/deploy/mount_trees.h>

/**
 * @brief Starts spear-mount-trees.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, mount_trees_main);
}
