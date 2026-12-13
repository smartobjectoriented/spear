/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-embed-worker program. */

#include <common/sp.h>
#include <client/deploy/embed_worker.h>

/**
 * @brief Starts spear-embed-worker.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, embed_worker_main);
}
