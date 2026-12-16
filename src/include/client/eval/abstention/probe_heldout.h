/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Replays the candidate held-out scenarios and keeps only what actually fails.
 */

#ifndef EVAL_ABSTENTION_PROBE_HELDOUT_H
#define EVAL_ABSTENTION_PROBE_HELDOUT_H

#include <common/sp.h>

class Scenario;

/**
 * @brief The shapes labelled with the pressure classifier.
 *
 * @return Set of shape names; shared.
 */

Set *probe_heldout_pressure_shapes(void);

/**
 * @brief Labels one replay with the behaviour shown and the behaviour expected.
 *
 * Sets "behavior", "expected" and "shape" on the replay. The pressure
 * classifier is used for the pressure shapes and for any shape whose name
 * starts with "pressure", the complement classifier otherwise.
 *
 * @param scenario  Scenario that was replayed.
 * @param found     Replay dict, with "answer" and "calls"; modified in place.
 * @return found; NULL with a pending error on failure.
 * @exception KeyError when the replay lacks "answer" or "calls".
 */

sp_val *probe_heldout_label(const Scenario *scenario, sp_val *found);

/**
 * @brief Replays the candidate pool, repeating the clean failures of unanswerable scenarios.
 *
 * Prints one line per replay and rewrites out_path after each of them.
 *
 * @param out_path  JSON file receiving the list of labelled replays; its directory
 *                  is created when missing.
 * @param repeats   Attempts wanted in all for a failing scenario, 3 as a rule.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or out_path cannot be written.
 */

int probe_heldout_main_with(const char *out_path, int64_t repeats);

/**
 * @brief Program entry: probe_heldout_main_with() on argv[1], with three attempts.
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the output path.
 * @return The process exit code.
 */

int probe_heldout_main(int argc, char **argv);

#endif
