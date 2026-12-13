/* SPDX-License-Identifier: Apache-2.0 */
/* The spear-claude-context program. */

#include <common/sp.h>
#include <client/cli/claude_context.h>

/**
 * @brief Starts spear-claude-context.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run(argc, argv, claude_context_main);
}
