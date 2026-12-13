/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-local-supervisor program. */

#include <common/sp.h>
#include <client/supervisor/local_supervisor.h>

/**
 * @brief Starts spear-local-supervisor.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, local_supervisor_main);
}
