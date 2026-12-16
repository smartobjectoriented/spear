/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The spear-standard program. Standards: container check and human reviews. */

#include <common/sp.h>
#include <client/spear-standard/standard_check.h>
#include <client/standard/standard_review.h>
#include <client/standard/standard_structure_review.h>

/** @brief The subcommands, in the order the help lists them. */

static const struct sp_command commands[] = {
	{ "check", StandardCheck::main, "which standards the image carries, at container start" },
	{ "review", StandardReview::main, "human review of a standard's extraction" },
	{ "structure-review", StandardStructureReview::main, "human review of derived table geometry" },
	{ NULL },
};

/**
 * @brief Starts spear-standard: runs the subcommand its first argument names.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run_commands(argc, argv, commands);
}
