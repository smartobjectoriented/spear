/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-runner program. */

#include <common/sp.h>
#include <client/benchmarks/runner.h>

/**
 * @brief Starts spear-runner.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, runner_main);
}
