/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-corpus-mcp program. */

#include <common/sp.h>
#include <client/cli/corpus_mcp.h>

/**
 * @brief Starts spear-corpus-mcp.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, corpus_mcp_main);
}
