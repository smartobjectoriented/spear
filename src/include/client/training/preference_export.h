/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Non-interactive export command for paired and unpaired preference data.
 */

#ifndef TRAINING_PREFERENCE_EXPORT_H
#define TRAINING_PREFERENCE_EXPORT_H

#include <common/sp.h>

/**
 * @brief Mines grounded preference data from the episodes of a training store.
 *
 * Takes --source and --output, and optionally --profile, --train-percent,
 * --validation-percent, --test-percent, --max-approximate-tokens, --project,
 * --split, --superseded-memory-id, --allow-external-web, --dry-run,
 * --report-only and --rebuild-index. Prints the dataset directory and the
 * quality report as indented JSON with sorted keys.
 *
 * @param argc  Argument count, program name included.
 * @param argv  Arguments.
 * @return 0 on success, 2 on a usage error, 1 when the export fails.
 */

int preference_export_main(int argc, char **argv);

#endif
