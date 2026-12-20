/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Starts the worker session a supervisor plan names, through the bridge, as
 * ChatGPT would, and waits until it is idle.
 *
 * It is the operator's action: the supervisor itself never starts a session,
 * and dispatches only into an idle one.
 */

#ifndef SUPERVISOR_SUPERVISOR_WORKER_H
#define SUPERVISOR_SUPERVISOR_WORKER_H

#include <common/sp.h>

class SupervisorWorker;

/**
 * @brief Starts the worker session a supervisor plan names.
 */

class SupervisorWorker {
public:
	/**
	 * @brief Entry point of spearka-chat supervisor worker.
	 *
	 *     spearka-chat supervisor worker URL STATE_DIR CWD GROUP
	 *
	 * URL is the bridge's MCP endpoint, STATE_DIR the state directory holding
	 * its token; an empty CWD or GROUP is not passed on. Prints the session's id
	 * on the standard output once it is idle, progress on the standard error.
	 *
	 * @param argc  Argument count.
	 * @param argv  Argument vector.
	 * @return 0 when the session is idle; 1 when the bridge refused or the
	 *         session did not become idle; 2 on a usage error.
	 */

	static int main(int argc, char **argv);
};

#endif
