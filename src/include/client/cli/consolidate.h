/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Merges users' workspace knowledge into the team's common store.
 *
 *     spearka-chat setup consolidate [--into COMMON] FROM.sqlite3... [--workspaces a,b] [--apply]
 *
 * COMMON defaults to $SPEARKA_COMMON_STATE_DIR/knowledge.sqlite3 and is created
 * on the first --apply. Each FROM is a user's own store: ~/.local/state/spearka
 * on a workstation, the state directory mounted on /state in a container.
 * Without --apply nothing is written and the report says what would be.
 *
 * The next image built with --knowledge ships the result.
 */

#ifndef CLI_CONSOLIDATE_H
#define CLI_CONSOLIDATE_H

#include <common/sp.h>

class Consolidate;

/**
 * @brief The spearka-chat setup consolidate command: merges users' workspace knowledge into the team's common store.
 */

class Consolidate {
public:
	/**
	 * @brief Entry point of spearka-chat setup consolidate.
	 *
	 * @param argc  Argument count.
	 * @param argv  Argument vector.
	 * @return 0; 1 when a record conflicts or a store cannot be read or written;
	 *         2 on a usage error.
	 */

	static int main(int argc, char **argv);
};

#endif
