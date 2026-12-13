/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-abstention-topup program. */

#include <common/sp.h>
#include <client/eval/abstention/topup.h>

/**
 * @brief Starts spear-abstention-topup.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, topup_main);
}
