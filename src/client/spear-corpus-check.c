/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-corpus-check program. */

#include <common/sp.h>
#include <client/deploy/corpus_check.h>

/**
 * @brief Starts spear-corpus-check.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, corpus_check_main);
}
