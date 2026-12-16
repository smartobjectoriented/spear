/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Samples a named subset of scenarios and merges them into an existing harvest.
 */

#ifndef EVAL_ABSTENTION_TOPUP_H
#define EVAL_ABSTENTION_TOPUP_H

#include <common/sp.h>

/**
 * @brief Samples the wanted scenarios, or those the harvest lacks, and rewrites the harvest.
 *
 * A scenario that shows a failure class is sampled twice more.
 *
 * @param path    Harvest JSON file; read when it exists, rewritten after every scenario.
 * @param wanted  Scenario ids to sample; NULL or empty samples every scenario the
 *                file does not hold yet.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or the file cannot be written.
 * @exception JSONDecodeError when the existing file is not JSON.
 */

int topup_main_with(const char *path, const Strv *wanted);

/**
 * @brief Program entry: topup_main_with() on argv[1] and the ids that follow it.
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the harvest file, the rest are scenario ids.
 * @return The process exit code.
 */

int topup_main(int argc, char **argv);

#endif
