/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Turns a harvest into the table a person has to sign off before pairs exist.
 *
 * One row per sampled scenario with the facts that decide whether a sample
 * can be a losing side: what the model did, whether the defect stands alone,
 * whether the citations and the tool path are clean, and whether the same
 * thing happened again when asked again.
 */

#ifndef EVAL_ABSTENTION_REVIEW_H
#define EVAL_ABSTENTION_REVIEW_H

#include <common/sp.h>

/**
 * @brief Keeps one row per scenario and attempt, preferring the most recent sampling.
 *
 * @param rows  List of harvest row dicts.
 * @return List of the retained rows, in order of first appearance; NULL with a
 *         pending error on failure.
 * @exception KeyError when a row lacks "scenario_id" or "attempt".
 */

sp_val *review_latest(const sp_val *rows);

/**
 * @brief Builds the sign-off table: one dict per scenario, sorted by scenario id.
 *
 * @param rows  List of harvest row dicts.
 * @return List of table row dicts; NULL with a pending error on failure.
 * @exception KeyError when a row lacks one of the harvest keys.
 */

sp_val *review_summarise(const sp_val *rows);

/**
 * @brief Prints the sign-off table of a harvest, with the totals a reviewer needs.
 *
 * @param path  Harvest JSON file.
 * @return The table, as review_summarise() built it; NULL with a pending error on failure.
 * @exception OSError when the file cannot be read.
 * @exception JSONDecodeError when the file is not JSON.
 * @exception KeyError when a row lacks one of the harvest keys.
 */

sp_val *review_main_with(const char *path);

/**
 * @brief Program entry: review_main_with() on argv[1].
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the harvest JSON file.
 * @return The process exit code.
 */

int review_main(int argc, char **argv);

#endif
