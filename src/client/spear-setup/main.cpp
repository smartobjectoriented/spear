/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The spear-setup program. Machine and image set-up. */

#include <common/sp.h>
#include <client/spear-setup/backend_select.h>
#include <client/spear-setup/bake_state.h>
#include <client/spear-setup/machine_config.h>
#include <client/spear-setup/consolidate.h>
#include <client/spear-setup/sandbox_probe.h>

/** @brief The subcommands, in the order the help lists them. */

static const struct sp_command commands[] = {
	{ "machine-config", machine_config_main, "write client/local.conf from what the machine has" },
	{ "backend-select", backend_select_main, "pick the chat backend at start-up" },
	{ "bake-state", bake_state_main, "write a user's state into an image" },
	{ "consolidate", Consolidate::main, "merge users' workspace knowledge into the common store" },
	{ "sandbox-probe", SandboxProbe::main, "whether the harness's sandbox runs here" },
	{ NULL },
};

/**
 * @brief Starts spear-setup: runs the subcommand its first argument names.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run_commands(argc, argv, commands);
}
