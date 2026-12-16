/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The spear-bridge program. The MCP bridge that lets another assistant drive a SPEAR session. */

#include <common/sp.h>
#include <client/bridge/bridge_stats.h>
#include <client/bridge/bridge_watch.h>
#include <client/bridge/chatgpt_bridge.h>

/** @brief The subcommands, in the order the help lists them. */

static const struct sp_command commands[] = {
	{ "serve", chatgpt_bridge_main, "a SPEAR session driven over MCP (ChatGPT bridge)" },
	{ "stats", bridge_stats_main, "statistics on a session the bridge drives" },
	{ "watch", bridge_watch_main, "follow a session the bridge drives" },
	{ NULL },
};

/**
 * @brief Starts spear-bridge: runs the subcommand its first argument names.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run_commands(argc, argv, commands);
}
