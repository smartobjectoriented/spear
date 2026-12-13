/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-abstention-replay-heldout program. */

#include <common/sp.h>
#include <client/eval/abstention/replay_heldout.h>

/**
 * @brief Starts spear-abstention-replay-heldout.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, replay_heldout_main);
}
