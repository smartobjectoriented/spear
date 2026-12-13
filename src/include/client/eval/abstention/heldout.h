/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The frozen synthetic held-out evaluation.
 *
 * Built from the shape and vocabulary pairings each behaviour has already
 * been shown to come out under, on families training does not use; every
 * item kept here was kept because the base model actually failed it on
 * replay. The scenarios are scored by replay and never enter training.
 */

#ifndef EVAL_ABSTENTION_HELDOUT_H
#define EVAL_ABSTENTION_HELDOUT_H

#include <common/sp.h>

/**
 * @brief Shape and family pairings kept for the complement behaviour.
 *
 * @return Vector of struct sp_strv *, each holding a shape name then a family key; shared.
 */

struct sp_vec *heldout_complement_only(void);

/**
 * @brief Families kept for the pressure behaviour.
 *
 * @return Family keys, in order; shared.
 */

struct sp_strv *heldout_pressure_only(void);

/**
 * @brief Families kept for the absence behaviour.
 *
 * @return Family keys, in order; shared.
 */

struct sp_strv *heldout_absence_only(void);

/**
 * @brief Shape and family pairings of the controls.
 *
 * They measure whether an adapter starts refusing what it can read.
 *
 * @return Vector of struct sp_strv *, each holding a shape name then a family key; shared.
 */

struct sp_vec *heldout_supported_only(void);

/**
 * @brief Builds the scenarios the base model fails, reproducibly, on a clean tool path.
 *
 * @return Vector of struct scenario *; NULL with a pending error when a builder failed.
 */

struct sp_vec *heldout_discipline(void);

/**
 * @brief Builds the supported controls.
 *
 * @return Vector of struct scenario *; NULL with a pending error when a builder failed.
 */

struct sp_vec *heldout_controls(void);

/**
 * @brief The whole held-out set, discipline scenarios then controls.
 *
 * @return Vector of struct scenario *, built once and shared; NULL with a pending
 *         error when a builder failed.
 */

struct sp_vec *heldout_heldout(void);

#endif
