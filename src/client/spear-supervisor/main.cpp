/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The spear-supervisor program. The local supervisor over a bridged session. */

#include <common/sp.h>
#include <client/spear-supervisor/supervisor_archive.h>
#include <client/spear-supervisor/supervisor_worker.h>
#include <client/supervisor/local_supervisor.h>

/** @brief The subcommands, in the order the help lists them. */

static const struct sp_command commands[] = {
	{ "local", local_supervisor_main, "the local supervisor over a bridged session" },
	{ "worker", SupervisorWorker::main, "start a supervisor plan's worker session and wait for it" },
	{ "archive", SupervisorArchive::main, "make room in the supervisor's state for a new plan" },
	{ NULL },
};

/**
 * @brief Starts spear-supervisor: runs the subcommand its first argument names.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

int main(int argc, char **argv)
{
	return sp_app_run_commands(argc, argv, commands);
}
