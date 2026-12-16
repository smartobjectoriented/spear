/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Writes the held-out manifest and hashes everything that must not move again.
 *
 * The hashes are the pre-training reference: if any of these files changes
 * after a run starts, the run's numbers stop meaning what they claimed to
 * mean.
 */

#ifndef EVAL_ABSTENTION_FREEZE_H
#define EVAL_ABSTENTION_FREEZE_H

#include <common/sp.h>

/**
 * @brief The real cases reserved for evaluation.
 *
 * @return Case names, in order; shared.
 */

Strv *freeze_real_heldout(void);

/**
 * @brief The real cases an adapter must not regress on.
 *
 * @return Case names, in order; shared.
 */

Strv *freeze_regression_anchors(void);

/**
 * @brief Builds one row per held-out scenario, with the behaviour the base model showed.
 *
 * @param baselines  Dict from scenario id to the behaviour of the first attempt.
 * @return List of manifest row dicts; NULL with a pending error on failure.
 */

sp_val *freeze_manifest(const sp_val *baselines);

/**
 * @brief Hashes a file.
 *
 * @param path  File to read.
 * @return The SHA-256 of its bytes as 64 hexadecimal digits; NULL with a pending error.
 * @exception OSError when the file cannot be read.
 */

char *freeze_sha256(const char *path);

/**
 * @brief Writes heldout_eval.jsonl into the state directory and prints the frozen hashes.
 *
 * @param state_dir      Directory holding the preference files; receives the manifest.
 * @param baseline_path  JSON file of baseline replays; first attempts give the baselines.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when a file cannot be read or the manifest cannot be written.
 * @exception JSONDecodeError when the baseline file is not JSON.
 * @exception KeyError when a first-attempt row lacks "scenario_id" or "behavior".
 */

int freeze_main_with(const char *state_dir, const char *baseline_path);

/**
 * @brief Program entry: freeze_main_with() on argv[1] and argv[2].
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the state directory, argv[2] the baseline file.
 * @return The process exit code.
 */

int freeze_main(int argc, char **argv);

#endif
