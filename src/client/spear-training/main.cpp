/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The spear-training program. Training data: readiness, bundles and exports. */

#include <common/sp.h>
#include <client/training/preference_export.h>
#include <client/training/training_export.h>
#include <client/training/training_main.h>

/** @brief The subcommands, in the order the help lists them. */

static const struct sp_command commands[] = {
	{ "export", training_export_main, "export SFT data" },
	{ "preference-export", preference_export_main, "export preference data" },
	{ "readiness", training_main_main, "how ready the training store is", true },
	{ "freeze", training_main_main, "freeze the training store into bundles", true },
	{ "inspect-bundle", training_main_main, "describe a bundle", true },
	{ "validate-bundle", training_main_main, "check a bundle", true },
	{ NULL },
};

/**
 * @brief Starts spear-training: runs the subcommand its first argument names.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run_commands(argc, argv, commands);
}
