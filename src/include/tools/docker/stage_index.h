/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Exports selected vector-store collections without copying or opening the
 * host store for writing.
 *
 * Only the selected collections are copied, their records and their graphs
 * as they are: no embedding is recomputed. The build host must stop indexing
 * while exporting: the source is compared before and after the copy, and a
 * change fails the export.
 */

#ifndef SCRIPTS_DOCKER_STAGE_INDEX_H
#define SCRIPTS_DOCKER_STAGE_INDEX_H

#include <common/sp.h>

/**
 * @brief Copies the selected collections of a store into a new one.
 *
 * @param index  Directory of the host store.
 * @param out    Directory of the staged store; must not exist.
 * @param keep   Dict mapping collection names to human-readable corpus names.
 * @return Dict {collection name: number of records} of the collections
 *         copied; NULL with a pending error, the destination then removed.
 * @exception RuntimeError when out exists, a writer is active on the source,
 *            the source changed during the copy or the staged store fails its
 *            integrity check.
 */

sp_val *stage_index_export_index(const char *index, const char *out, const sp_val *keep);

/**
 * @brief Program entry: stages the index of the baked corpora into OUT.
 *
 * @param argc  Argument count.
 * @param argv  Arguments: [--bake a,b] [--registry FILE] [--index DIR] OUT.
 * @return 0; 1 on an error; 2 on a command-line mistake.
 */

int stage_index_main(int argc, char **argv);

#endif
