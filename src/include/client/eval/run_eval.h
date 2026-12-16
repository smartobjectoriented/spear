/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Retrieval-only eval harness: measures what actually lands in the prompt,
 * without ever calling the model. A few seconds per run.
 *
 * The question set describes one tree, so it lives with that tree's owner:
 * SPEAR_EVAL_QUESTIONS and SPEAR_EVAL_COLLECTION supply the defaults.
 *
 * Metric: recall@k, whether the question saw at least one of its expected
 * files in the injected context. The set of files the retrieval reports is
 * read, so the measure is taken after truncation to the context budget: a
 * chunk that was found but cut by the budget counts as a failure, which is
 * exactly what the model sees.
 */

#ifndef EVAL_RUN_EVAL_H
#define EVAL_RUN_EVAL_H

#include <common/sp.h>

/**
 * @brief Gives the directory of the eval programs in the application tree.
 *
 * @return The eval directory.
 */

const char *run_eval_here(void);

/**
 * @brief Entry point of the retrieval eval.
 *
 * Options: --collection NAME, --questions FILE, --json FILE. Prints the
 * recall per question class and overall, the latency, and the misses;
 * --json also writes one row per question.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return 0 on success, 1 when the collection or the question set is not
 *         named or the run fails.
 */

int run_eval_main(int argc, char **argv);

#endif
