/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-supervisor-archive program. */

#include <common/sp.h>
#include <client/deploy/supervisor_archive.h>

/**
 * @brief Starts spear-supervisor-archive.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, supervisor_archive_main);
}
