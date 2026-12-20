/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Summarises the corpus index of an installation: the active embedder, then
 * every collection with its record count and the model it was indexed with.
 *
 * The installer prints it as its last check, so that a machine whose indexes
 * were copied over shows what it received.
 */

#ifndef CLI_INDEX_STATUS_H
#define CLI_INDEX_STATUS_H

#include <common/sp.h>

class IndexStatus;

/**
 * @brief Summarises the corpus index of an installation.
 */

class IndexStatus {
public:
	/**
	 * @brief Entry point of spearka-chat corpus status.
	 *
	 *     spearka-chat corpus status [STORE]
	 *
	 * STORE defaults to the vector-store directory of the state directory.
	 * The store is only read; benchmark collections (bench_*) are left out.
	 *
	 * @param argc  Argument count.
	 * @param argv  Argument vector.
	 * @return 0 once the summary is printed, 1 when there is no store or it
	 *         cannot be read.
	 */

	static int main(int argc, char **argv);
};

#endif
