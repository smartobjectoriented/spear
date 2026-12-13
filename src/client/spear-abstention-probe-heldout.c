/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-abstention-probe-heldout program. */

#include <common/sp.h>
#include <client/eval/abstention/probe_heldout.h>

/**
 * @brief Starts spear-abstention-probe-heldout.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, probe_heldout_main);
}
