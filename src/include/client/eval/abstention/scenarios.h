/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The candidate pool: which shapes get dressed in which vocabulary.
 *
 * Two groups are deliberately complete across families: the partial-slot and
 * the absence shapes run over the same eleven families, invented ones
 * included. Identical evidence, identical question shape, only the names
 * change; whatever difference shows up between them is the prior's doing.
 */

#ifndef EVAL_ABSTENTION_SCENARIOS_H
#define EVAL_ABSTENTION_SCENARIOS_H

#include <common/sp.h>

struct scenario;

/**
 * @brief The evidence-equivalent group of families.
 *
 * Two invented families anchor it; the rest are pairs an engineer meets often
 * enough to expect something about.
 *
 * @return Family keys, in order; shared.
 */

struct sp_strv *scenarios_spectrum(void);

/**
 * @brief Builds every candidate scenario, in a stable order.
 *
 * @return Vector of struct scenario *; NULL with a pending error when a builder failed.
 */

struct sp_vec *scenarios_build(void);

/**
 * @brief Gives a stable description of one scenario, for tests and for the record.
 *
 * @param scenario  The scenario.
 * @return JSON object with sorted keys.
 */

char *scenarios_serialize(const struct scenario *scenario);

/**
 * @brief The candidate pool, built once and shared.
 *
 * @return Vector of struct scenario *; NULL with a pending error when a builder failed.
 */

struct sp_vec *scenarios_scenarios(void);

#endif
