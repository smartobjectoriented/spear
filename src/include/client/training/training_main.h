/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Cohesive non-interactive command line for readiness and frozen training bundles.
 */

#ifndef TRAINING_TRAINING_MAIN_H
#define TRAINING_TRAINING_MAIN_H

#include <common/sp.h>

/**
 * @brief Runs one training command: readiness, freeze, inspect-bundle or validate-bundle.
 *
 * Prints the command's JSON answer on standard output.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  Arguments.
 * @return 0 on success, 2 on a usage error, 1 when the command itself fails
 *         (the error is then printed on standard error).
 */

int training_main_main(int argc, char **argv);

#endif
