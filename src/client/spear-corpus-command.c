/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-corpus-command program. */

#include <common/sp.h>
#include <client/deploy/corpus_command.h>

/**
 * @brief Starts spear-corpus-command.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, corpus_command_main);
}
