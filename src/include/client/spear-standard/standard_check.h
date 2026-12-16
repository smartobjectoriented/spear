/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Reports, when a container starts, which standards the image carries, and
 * binds the only one when there is no ambiguity about which one is meant.
 *
 * An image that carries a standard nothing is bound to opens looking capable
 * and answers every normative question from the source tree. The binding is
 * computed by the harness, never written by hand: it carries fingerprints of
 * the corpus and of the retrieval configuration, and a fabricated one passes
 * inspection and fails later.
 */

#ifndef SPEAR_STANDARD_STANDARD_CHECK_H
#define SPEAR_STANDARD_STANDARD_CHECK_H

#include <common/sp.h>

class StandardCheck;

/**
 * @brief Reports which standards the image carries when a container starts.
 */

class StandardCheck {
public:
	/**
	 * @brief Entry point of spear-standard check.
	 *
	 * Never fails the start: a store that cannot be read is reported as
	 * unavailable.
	 *
	 * @param argc  Argument count.
	 * @param argv  Argument vector; no argument is read.
	 * @return 0.
	 */

	static int main(int argc, char **argv);
};

#endif
