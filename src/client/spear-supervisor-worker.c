/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-supervisor-worker program. */

#include <common/sp.h>
#include <client/deploy/supervisor_worker.h>

/**
 * @brief Starts spear-supervisor-worker.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, supervisor_worker_main);
}
