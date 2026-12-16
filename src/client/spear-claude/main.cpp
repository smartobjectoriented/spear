/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The spear-claude program. SPEAR context and content for Claude Code. */

#include <common/sp.h>
#include <client/cli/claude_context.h>
#include <client/spear-claude/claude_export.h>

/** @brief The subcommands, in the order the help lists them. */

static const struct sp_command commands[] = {
	{ "context", claude_context_main, "what SPEAR adds to every request, for Claude Code" },
	{ "export", claude_export_main, "the rules and skills of this install, for Claude Code" },
	{ NULL },
};

/**
 * @brief Starts spear-claude: runs the subcommand its first argument names.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run_commands(argc, argv, commands);
}
