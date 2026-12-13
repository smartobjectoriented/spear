/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-knowledge-bench program. */

#include <common/sp.h>
#include <client/eval/knowledge/knowledge_bench.h>

/**
 * @brief Starts spear-knowledge-bench.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, knowledge_bench_main);
}
