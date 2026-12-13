/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-archive-worker program. */

#include <common/sp.h>
#include <client/cli/archive_worker.h>

/**
 * @brief Starts spear-archive-worker.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, archive_worker_main);
}
