/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-capabilities-bench program. */

#include <common/sp.h>
#include <client/eval/capabilities/capabilities_bench.h>

/**
 * @brief Starts spear-capabilities-bench.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, capabilities_bench_main);
}
