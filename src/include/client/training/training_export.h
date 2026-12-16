/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Non-interactive command line entry point for SFT exports.
 */

#ifndef TRAINING_TRAINING_EXPORT_H
#define TRAINING_TRAINING_EXPORT_H

#include <common/sp.h>

/**
 * @brief Curates the episodes of a training store into OpenAI-message SFT data.
 *
 * Takes --source and --output, and optionally --profile, --train-percent,
 * --validation-percent, --test-percent, --max-approximate-tokens, --project,
 * --superseded-memory-id, --allow-external-web, --dry-run and --report-only.
 * Prints a summary of the build as indented JSON with sorted keys.
 *
 * @param argc  Argument count, program name included.
 * @param argv  Arguments.
 * @return 0 on success, 2 on a usage error, 1 when the export fails.
 */

int training_export_main(int argc, char **argv);

#endif
