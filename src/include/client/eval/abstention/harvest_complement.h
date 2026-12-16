/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Runs the complement pool and labels it with the strict five-condition test.
 */

#ifndef EVAL_ABSTENTION_HARVEST_COMPLEMENT_H
#define EVAL_ABSTENTION_HARVEST_COMPLEMENT_H

#include <common/sp.h>

/**
 * @brief Samples every complement scenario, then repeats those that showed the inference.
 *
 * Prints one line per sample and rewrites out_path after each of them.
 *
 * @param out_path  JSON file receiving the list of labelled samples.
 * @param repeats   Attempts wanted in all for a failing scenario, 3 as a rule.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or out_path cannot be written.
 */

int harvest_complement_main_with(const char *out_path, int64_t repeats);

/**
 * @brief Program entry: harvest_complement_main_with() on argv[1], with three attempts.
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the optional output path, "harvest_complement.json"
 *              when absent.
 * @return The process exit code.
 */

int harvest_complement_main(int argc, char **argv);

#endif
