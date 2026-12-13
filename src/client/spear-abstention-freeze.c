/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-abstention-freeze program. */

#include <common/sp.h>
#include <client/eval/abstention/freeze.h>

/**
 * @brief Starts spear-abstention-freeze.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, freeze_main);
}
