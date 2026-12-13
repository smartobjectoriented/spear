/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-abstention-build-pairs program. */

#include <common/sp.h>
#include <client/eval/abstention/build_pairs.h>

/**
 * @brief Starts spear-abstention-build-pairs.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, build_pairs_main);
}
