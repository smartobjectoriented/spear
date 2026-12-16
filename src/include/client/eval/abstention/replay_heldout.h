/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Samples the current base model on the reserved evaluation scenarios.
 */

#ifndef EVAL_ABSTENTION_REPLAY_HELDOUT_H
#define EVAL_ABSTENTION_REPLAY_HELDOUT_H

#include <common/sp.h>

class Scenario;

/**
 * @brief Labels one replay with the behaviour shown and the behaviour expected.
 *
 * Sets "behavior" and "expected" on the replay. The pressure classifier is
 * used when the scenario's gap type is a pressure one, the complement
 * classifier otherwise.
 *
 * @param scenario  Scenario that was replayed.
 * @param found     Replay dict, with "answer" and "calls"; modified in place.
 * @return found; NULL with a pending error on failure.
 * @exception KeyError when the replay lacks "answer" or "calls".
 */

sp_val *replay_heldout_label(const Scenario *scenario, sp_val *found);

/**
 * @brief Replays the held-out set once and writes the labelled rows.
 *
 * Prints one line per replay and rewrites out_path after each of them.
 *
 * @param out_path  JSON file receiving the list of labelled replays; its directory
 *                  is created when missing.
 * @return 0; -1 with a pending error on failure.
 * @exception OSError when the endpoint cannot be reached or out_path cannot be written.
 */

int replay_heldout_main_with(const char *out_path);

/**
 * @brief Program entry: replay_heldout_main_with() on argv[1].
 *
 * @param argc  Number of arguments.
 * @param argv  Arguments; argv[1] is the output path.
 * @return The process exit code.
 */

int replay_heldout_main(int argc, char **argv);

#endif
