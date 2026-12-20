/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Selects the workspace knowledge an image carries as its common state.
 *
 *     spearka-tools stage-knowledge --workspaces so3,so3-doc OUT
 *     spearka-tools stage-knowledge --workspaces all OUT
 *
 * Only ACTIVE records of the named workspaces travel, each with its current
 * version alone: a proposal nobody accepted, a revoked record and the wording
 * a record had before it was amended are one user's, not the team's. Ad hoc
 * workspaces never travel, since they are named after a path on this host.
 *
 * The records come from the team's common store, $SPEARKA_COMMON_STATE_DIR,
 * where spearka-chat setup consolidate merges what users have learned; without one, from
 * the builder's own store. With no workspace named, OUT is left empty and the
 * image has no common knowledge.
 */

#ifndef SCRIPTS_DOCKER_STAGE_KNOWLEDGE_H
#define SCRIPTS_DOCKER_STAGE_KNOWLEDGE_H

#include <common/sp.h>

/**
 * @brief Program entry: stages OUT/knowledge.sqlite3.
 *
 * @param argc  Argument count.
 * @param argv  Arguments: [--workspaces a,b|all] [--store FILE] OUT.
 * @return 0; 1 when a named workspace has no knowledge, or on an error; 2 on
 *         a command-line mistake.
 */

int stage_knowledge_main(int argc, char **argv);

#endif
