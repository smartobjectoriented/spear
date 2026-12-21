/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Where this installation keeps what a session accumulates.
 *
 * One answer, in one place: the contract is the environment variable, and
 * the default is where a workstation puts it when nobody has said otherwise.
 */

#ifndef STATE_STATE_PATHS_H
#define STATE_STATE_PATHS_H

#include <common/sp.h>

/**
 * @brief The state root: SPEARKA_STATE_DIR, else the per-user default.
 *
 * @return sp_app_state_dir(); it is not created.
 */

const char *state_paths_state_dir(void);

/**
 * @brief The common state root, SPEARKA_COMMON_STATE_DIR.
 *
 * Read, never written: what a team ships to everyone who runs an image,
 * under each user's own state.
 *
 * @return The directory, or NULL when the variable is unset or empty.
 */

const char *state_paths_common_dir(void);

/**
 * @brief The normative-standard store inside the state root.
 *
 * SPEARKA_STANDARDS_ROOT moves the store without moving anything else a
 * session accumulates, so an extraction evaluation can read a second corpus
 * with the production store untouched.
 *
 * @return SPEARKA_STANDARDS_ROOT, else `<state root>/standards`.
 */

const char *state_paths_standards_root(void);

/**
 * @brief Tells whether this process is a test run.
 *
 * @return true for a test program, false for the harness itself.
 */

bool state_paths_under_test(void);

/**
 * @brief A per-process temporary state root when this is a test run.
 *
 * A test that names no state is given this instead of the defaults, which
 * are a person's own: their index, their audit trail, their knowledge. The
 * directory is created on the first call and removed when the process exits.
 *
 * @return The directory, or NULL when this is not a test run.
 */

const char *state_paths_test_state_root(void);

#endif
