/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Makes room in the supervisor's state directory for a new plan.
 *
 * A state directory holds one plan's run. Started with another plan, the run
 * it holds is kept under runs/ when it is over (done, blocked or stopped) and
 * refused while it is still going or awaits a review.
 */

#ifndef SUPERVISOR_SUPERVISOR_ARCHIVE_H
#define SUPERVISOR_SUPERVISOR_ARCHIVE_H

#include <common/sp.h>

class SupervisorArchive;

/**
 * @brief Makes room in the supervisor's state directory for a new plan.
 */

class SupervisorArchive {
public:
	/**
	 * @brief Entry point of spearka-chat supervisor archive.
	 *
	 *     spearka-chat supervisor archive CONF PLAN
	 *
	 * CONF is the supervisor's state directory, PLAN the plan about to start.
	 * Nothing is moved when the state is unreadable or already holds that plan.
	 *
	 * @param argc  Argument count.
	 * @param argv  Argument vector.
	 * @return 0 when the new plan may start, 1 when the state holds another
	 *         plan's run that is not over or the plan is invalid, 2 on a usage
	 *         error.
	 */

	static int main(int argc, char **argv);
};

#endif
