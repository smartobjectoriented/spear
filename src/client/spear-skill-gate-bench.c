/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-skill-gate-bench program. */

#include <common/sp.h>
#include <client/eval/skill_gate/skill_gate_bench.h>

/**
 * @brief Starts spear-skill-gate-bench.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, skill_gate_bench_main);
}
