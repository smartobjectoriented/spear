/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-bench-embedders program. */

#include <common/sp.h>
#include <client/eval/bench_embedders.h>

/**
 * @brief Starts spear-bench-embedders.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, bench_embedders_main);
}
