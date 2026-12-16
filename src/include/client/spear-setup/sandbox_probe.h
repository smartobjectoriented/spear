/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tells the container's entrypoint whether the harness's own sandbox can run
 * a command here.
 *
 * The probe is the real sandbox, not a simpler bwrap invocation: a weaker
 * probe passes inside a container where mounting proc is forbidden, and every
 * command of the session then fails on "sandbox unavailable".
 */

#ifndef SPEAR_SETUP_SANDBOX_PROBE_H
#define SPEAR_SETUP_SANDBOX_PROBE_H

#include <common/sp.h>

class SandboxProbe;

/**
 * @brief Tells the container's entrypoint whether the harness's own sandbox can run.
 */

class SandboxProbe {
public:
	/**
	 * @brief Entry point of spear-setup sandbox-probe.
	 *
	 * Runs /bin/true in the sandbox, on a temporary workspace removed afterwards.
	 *
	 * @param argc  Argument count.
	 * @param argv  Argument vector; no argument is read.
	 * @return 0 when the command ran, 1 when it did not or the probe failed.
	 */

	static int main(int argc, char **argv);
};

#endif
