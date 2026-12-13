/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-index-dir program. */

#include <common/sp.h>
#include <client/retrieval/index_dir.h>

/**
 * @brief Starts spear-index-dir.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, index_dir_main);
}
