/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-acceptance-child program. */

#include <common/sp.h>
#include <client/benchmarks/acceptance_child.h>

/**
 * @brief Starts spear-acceptance-child.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, acceptance_child_main);
}
