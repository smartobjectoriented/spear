/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Assembles the trainer records, choosing a real losing answer where one
 * exists.
 */

#ifndef EVAL_ABSTENTION_ASSEMBLE_H
#define EVAL_ABSTENTION_ASSEMBLE_H

#include <common/sp.h>

/**
 * @brief Builds one preference record per authored pair.
 *
 * The losing side is the sampled answer when it shows the defect the pair is
 * built to elicit, else the answer authored for that pair, else the fallback
 * of its class. Where the model kept looking, its own settled context is the
 * prompt.
 *
 * @param samples  List of sample dicts ("pair_id", "sampled_answer", "extra_rounds",
 *                 "prompt"); may be empty.
 * @return List of record dicts, in the order of the pairs; NULL with a pending error
 *         on failure.
 * @exception KeyError when a sample lacks "pair_id" or a pair's class has no fallback.
 */

sp_val *assemble_assemble(const sp_val *samples);

/**
 * @brief Writes preference_train.jsonl from synthetic_samples.json and prints the counts.
 *
 * @param argc  Number of arguments; none is read.
 * @param argv  Arguments.
 * @return The process exit code.
 */

int assemble_main(int argc, char **argv);

#endif
