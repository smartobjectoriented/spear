/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-abstention-assemble program. */

#include <common/sp.h>
#include <client/eval/abstention/assemble.h>

/**
 * @brief Starts spear-abstention-assemble.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, assemble_main);
}
